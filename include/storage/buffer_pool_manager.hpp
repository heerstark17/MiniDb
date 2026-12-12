#pragma once

#include "storage/disk_manager.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <list>
#include <optional>
#include <span>
#include <unordered_map>
#include <vector>

namespace minidb {

class BufferPoolManager;
class TransactionPages;
class WritePageGuard;
struct WalTransaction;

// Returned spans are valid for the lifetime of the pin. The pool must outlive
// its guards. A moved-from guard owns no pin and rejects access.
class ReadPageGuard {
public:
    ~ReadPageGuard();
    ReadPageGuard(ReadPageGuard&& other) noexcept;
    ReadPageGuard& operator=(ReadPageGuard&& other) noexcept;
    ReadPageGuard(const ReadPageGuard&) = delete;
    ReadPageGuard& operator=(const ReadPageGuard&) = delete;

    PageId pageId() const;
    std::span<const std::uint8_t, PAGE_SIZE> bytes() const;

private:
    friend class BufferPoolManager;
    friend class WritePageGuard;

    ReadPageGuard(BufferPoolManager& pool, std::size_t frameIndex) noexcept;
    void requirePin() const;
    void release() noexcept;

    BufferPoolManager* pool_;
    std::size_t frameIndex_;
};

class WritePageGuard {
public:
    WritePageGuard(WritePageGuard&&) noexcept = default;
    WritePageGuard& operator=(WritePageGuard&&) noexcept = default;

    PageId pageId() const;
    std::span<const std::uint8_t, PAGE_SIZE> bytes() const;
    std::span<std::uint8_t, PAGE_SIZE> mutableBytes();

private:
    friend class BufferPoolManager;
    explicit WritePageGuard(ReadPageGuard pin) noexcept;
    ReadPageGuard pin_;
};

// Single-threaded cache. The disk or transaction staging area must outlive it.
class BufferPoolManager {
public:
    struct Stats {
        std::uint64_t fetchRequests = 0;
        std::uint64_t hits = 0;
        std::uint64_t misses = 0;
        std::uint64_t diskReads = 0;
        std::uint64_t diskWrites = 0;
        std::uint64_t diskAllocations = 0;
    };

    BufferPoolManager(DiskManager& disk, std::size_t capacity);
    BufferPoolManager(TransactionPages& transaction, std::size_t capacity);
    BufferPoolManager(const BufferPoolManager&) = delete;
    BufferPoolManager& operator=(const BufferPoolManager&) = delete;

    ReadPageGuard fetchRead(PageId pageId);
    WritePageGuard fetchWrite(PageId pageId);
    WritePageGuard newPage();
    std::uint64_t getPageCount() const;

    // Writes dirty resident pages to disk or transaction staging. A dirty page
    // must be unpinned to flush it. flushPage returns false if the page is absent.
    // Disk-backed writeback needs DiskManager::sync() for durability.
    bool flushPage(PageId pageId);
    void flushAll();

    // Requires a transaction-backed pool and no live guards. Stages remaining
    // dirty pages, transfers their images, and seals this pool against access.
    WalTransaction prepareWal();

    // Counts requests and attempted DiskManager calls through this pool.
    Stats stats() const;

    struct FrameInfo {
        std::optional<PageId> pageId;
        bool dirty;
    };
    std::vector<FrameInfo> snapshot() const;

private:
    friend class ReadPageGuard;
    friend class WritePageGuard;

    struct Frame {
        std::array<std::uint8_t, PAGE_SIZE> bytes{};
        std::optional<PageId> pageId;
        std::size_t pins = 0;
        bool dirty = false;
        std::list<std::size_t>::iterator recency;
    };

    std::size_t fetchFrame(PageId pageId);
    std::size_t loadFrame(PageId pageId, bool allocate);
    std::size_t chooseFrame() const;
    void touch(Frame& frame) noexcept;
    void writeIfDirty(const Frame& frame);
    void unpin(std::size_t index) noexcept;
    void requireActive() const;

    DiskManager& disk_;
    TransactionPages* transaction_ = nullptr;
    std::vector<Frame> frames_;
    std::vector<std::size_t> freeFrames_;
    std::unordered_map<PageId, std::size_t> resident_;
    std::list<std::size_t> recency_; // Most recent at the front.
    Stats stats_;
};

} // namespace minidb
