#include "storage/buffer_pool_manager.hpp"
#include "recovery/transaction_pages.hpp"

#include <algorithm>
#include <cassert>
#include <limits>
#include <stdexcept>
#include <utility>

namespace minidb {

ReadPageGuard::ReadPageGuard(BufferPoolManager& pool, std::size_t frameIndex) noexcept
    : pool_(&pool), frameIndex_(frameIndex) {}

ReadPageGuard::~ReadPageGuard() {
    release();
}

ReadPageGuard::ReadPageGuard(ReadPageGuard&& other) noexcept
    : pool_(std::exchange(other.pool_, nullptr)), frameIndex_(other.frameIndex_) {}

ReadPageGuard& ReadPageGuard::operator=(ReadPageGuard&& other) noexcept {
    if (this != &other) {
        release();
        pool_ = std::exchange(other.pool_, nullptr);
        frameIndex_ = other.frameIndex_;
    }
    return *this;
}

void ReadPageGuard::release() noexcept {
    if (pool_) {
        pool_->unpin(frameIndex_);
        pool_ = nullptr;
    }
}

void ReadPageGuard::requirePin() const {
    if (!pool_) {
        throw std::logic_error("Page guard no longer owns a pin");
    }
}

PageId ReadPageGuard::pageId() const {
    requirePin();
    return *pool_->frames_[frameIndex_].pageId;
}

std::span<const std::uint8_t, PAGE_SIZE> ReadPageGuard::bytes() const {
    requirePin();
    return pool_->frames_[frameIndex_].bytes;
}

WritePageGuard::WritePageGuard(ReadPageGuard pin) noexcept : pin_(std::move(pin)) {}

PageId WritePageGuard::pageId() const {
    return pin_.pageId();
}

std::span<const std::uint8_t, PAGE_SIZE> WritePageGuard::bytes() const {
    return pin_.bytes();
}

std::span<std::uint8_t, PAGE_SIZE> WritePageGuard::mutableBytes() {
    pin_.requirePin();
    auto& frame = pin_.pool_->frames_[pin_.frameIndex_];
    frame.dirty = true;
    return frame.bytes;
}

BufferPoolManager::BufferPoolManager(DiskManager& disk, std::size_t capacity)
    : disk_(disk), frames_(capacity) {
    if (capacity == 0) {
        throw std::invalid_argument("Buffer pool capacity must be positive");
    }
    freeFrames_.reserve(capacity);
    resident_.reserve(capacity);
    for (std::size_t index = capacity; index > 0; --index) {
        freeFrames_.push_back(index - 1);
        frames_[index - 1].recency = recency_.insert(recency_.end(), index - 1);
    }
}

BufferPoolManager::BufferPoolManager(TransactionPages& transaction, std::size_t capacity)
    : BufferPoolManager(transaction.disk_, capacity) {
    transaction_ = &transaction;
    requireActive();
    if (transaction.attached_) throw std::logic_error("Transaction already has a buffer pool");
    transaction.attached_ = true;
}

ReadPageGuard BufferPoolManager::fetchRead(PageId pageId) {
    return ReadPageGuard(*this, fetchFrame(pageId));
}

WritePageGuard BufferPoolManager::fetchWrite(PageId pageId) {
    return WritePageGuard(fetchRead(pageId));
}

WritePageGuard BufferPoolManager::newPage() {
    const auto count = getPageCount();
    if (count > std::numeric_limits<PageId>::max()) {
        throw std::overflow_error("Page ID space exhausted");
    }
    return WritePageGuard(ReadPageGuard(*this, loadFrame(static_cast<PageId>(count), true)));
}

std::uint64_t BufferPoolManager::getPageCount() const {
    requireActive();
    return transaction_ ? transaction_->wal_.finalPageCount : disk_.getPageCount();
}

BufferPoolManager::Stats BufferPoolManager::stats() const {
    return stats_;
}

std::vector<BufferPoolManager::FrameInfo> BufferPoolManager::snapshot() const {
    requireActive();
    std::vector<FrameInfo> result;
    result.reserve(frames_.size());
    for (const auto& frame : frames_) result.push_back({frame.pageId, frame.dirty});
    return result;
}

bool BufferPoolManager::flushPage(PageId pageId) {
    requireActive();
    const auto found = resident_.find(pageId);
    if (found == resident_.end()) {
        return false;
    }
    auto& frame = frames_[found->second];
    writeIfDirty(frame);
    frame.dirty = false;
    return true;
}

void BufferPoolManager::flushAll() {
    requireActive();
    for (const auto& frame : frames_) {
        if (frame.dirty && frame.pins != 0) {
            throw std::logic_error("Cannot flush a pinned dirty page");
        }
    }
    for (auto& frame : frames_) {
        writeIfDirty(frame);
        frame.dirty = false;
    }
}

WalTransaction BufferPoolManager::prepareWal() {
    requireActive();
    if (!transaction_) throw std::logic_error("WAL requires a transaction-backed pool");
    if (std::ranges::any_of(frames_, [](const Frame& frame) { return frame.pins != 0; })) {
        throw std::logic_error("Cannot prepare WAL with pinned pages");
    }
    flushAll();
    transaction_->sealed_ = true;
    return std::move(transaction_->wal_);
}

std::size_t BufferPoolManager::fetchFrame(PageId pageId) {
    requireActive();
    ++stats_.fetchRequests;
    const auto found = resident_.find(pageId);
    if (found != resident_.end()) {
        ++stats_.hits;
        auto& frame = frames_[found->second];
        if (frame.pins == std::numeric_limits<std::size_t>::max()) {
            throw std::overflow_error("Page pin count exhausted");
        }
        ++frame.pins;
        touch(frame);
        return found->second;
    }

    ++stats_.misses;
    if (pageId >= getPageCount()) {
        throw std::out_of_range("Page ID has not been allocated");
    }
    return loadFrame(pageId, false);
}

std::size_t BufferPoolManager::loadFrame(PageId pageId, bool allocate) {
    const auto index = chooseFrame();
    // Reserve the new mapping first. Remove it if I/O fails, leaving the
    // victim mapped and its dirty status intact.
    const auto entry = resident_.emplace(pageId, index).first;
    auto& frame = frames_[index];
    std::array<std::uint8_t, PAGE_SIZE> incoming{};
    try {
        if (!allocate) {
            const auto* staged = transaction_ ? transaction_->find(pageId) : nullptr;
            if (staged) {
                incoming = *staged;
            } else {
                ++stats_.diskReads;
                disk_.readPage(pageId, incoming.data());
            }
        }
        writeIfDirty(frame);
        if (allocate) {
            if (!transaction_) ++stats_.diskAllocations;
            const auto allocated = transaction_ ? transaction_->allocate() : disk_.allocatePage();
            if (allocated != pageId) {
                throw std::logic_error("Unexpected allocation page ID");
            }
        }
    } catch (...) {
        resident_.erase(entry);
        throw;
    }
    if (frame.pageId) {
        resident_.erase(*frame.pageId);
    } else {
        freeFrames_.pop_back();
    }
    frame.bytes = incoming;
    frame.pageId = pageId;
    frame.pins = 1;
    frame.dirty = false;
    touch(frame);
    return index;
}

std::size_t BufferPoolManager::chooseFrame() const {
    if (!freeFrames_.empty()) {
        return freeFrames_.back();
    }
    for (auto frame = recency_.rbegin(); frame != recency_.rend(); ++frame) {
        if (frames_[*frame].pins == 0) {
            return *frame;
        }
    }
    throw std::runtime_error("All buffer pool frames are pinned");
}

void BufferPoolManager::touch(Frame& frame) noexcept {
    recency_.splice(recency_.begin(), recency_, frame.recency);
}

void BufferPoolManager::writeIfDirty(const Frame& frame) {
    if (frame.dirty) {
        if (frame.pins != 0) {
            throw std::logic_error("Cannot flush a pinned dirty page");
        }
        if (transaction_) {
            transaction_->write(*frame.pageId, frame.bytes);
        } else {
            ++stats_.diskWrites;
            disk_.writePage(*frame.pageId, frame.bytes.data());
        }
    }
}

void BufferPoolManager::unpin(std::size_t index) noexcept {
    auto& frame = frames_[index];
    assert(frame.pins > 0);
    --frame.pins;
}

void BufferPoolManager::requireActive() const {
    if (transaction_ && transaction_->sealed_) {
        throw std::logic_error("Transaction page store is sealed");
    }
}

} // namespace minidb
