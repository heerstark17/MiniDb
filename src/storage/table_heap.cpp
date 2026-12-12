#include "storage/table_heap.hpp"
#include "common/serialization.hpp"
#include "storage/buffer_pool_manager.hpp"
#include "storage/slotted_page.hpp"

#include <algorithm>
#include <array>
#include <span>
#include <stdexcept>

namespace minidb {
namespace {

using Page = std::array<std::uint8_t, PAGE_SIZE>;

constexpr std::array<std::uint8_t, 4> HEAP_SIGNATURE{'M', 'D', 'H', 'P'};
constexpr std::uint16_t HEAP_VERSION = 1;
constexpr std::size_t VERSION_OFFSET = 4;
constexpr std::size_t COUNT_OFFSET = 6;
constexpr std::size_t DIRECTORY_OFFSET = 8;
constexpr std::size_t PAGE_ID_BYTES = 4;
constexpr std::size_t MAX_DATA_PAGES = (PAGE_SIZE - DIRECTORY_OFFSET) / PAGE_ID_BYTES;

Page encodeDirectory(std::span<const PageId> directory) {
    Page bytes{};
    std::ranges::copy(HEAP_SIGNATURE, bytes.begin());
    serializeUint16(HEAP_VERSION, bytes.data() + VERSION_OFFSET);
    serializeUint16(static_cast<std::uint16_t>(directory.size()), bytes.data() + COUNT_OFFSET);
    for (std::size_t index = 0; index < directory.size(); ++index) {
        serializeUint32(directory[index], bytes.data() + DIRECTORY_OFFSET + index * PAGE_ID_BYTES);
    }
    return bytes;
}

} // namespace

TableHeap::TableHeap(DiskManager* disk, BufferPoolManager* pool, PageId rootPageId)
    : disk_(disk), pool_(pool), rootPageId_(rootPageId) {}

TableHeap TableHeap::create(BufferPoolManager& pool) {
    TableHeap heap(nullptr, &pool, 0);
    heap.rootPageId_ = heap.allocatePage(encodeDirectory({}));
    return heap;
}

TableHeap TableHeap::open(BufferPoolManager& pool, PageId rootPageId) {
    TableHeap heap(nullptr, &pool, rootPageId);
    heap.readDirectory();
    return heap;
}

TableHeap TableHeap::create(DiskManager& disk) {
    TableHeap heap(&disk, nullptr, 0);
    heap.rootPageId_ = heap.allocatePage(encodeDirectory({}));
    return heap;
}

TableHeap TableHeap::open(DiskManager& disk, PageId rootPageId) {
    TableHeap heap(&disk, nullptr, rootPageId);
    heap.readDirectory();
    return heap;
}

PageId TableHeap::rootPageId() const {
    return rootPageId_;
}

RID TableHeap::insert(std::span<const std::uint8_t> record) {
    if (record.size() > SlottedPage::maxRecordSize()) {
        throw std::length_error("Record is too large for a table heap page");
    }
    auto directory = readDirectory();
    Page bytes{};
    SlottedPage page(bytes);
    for (const auto pageId : directory) {
        readPage(pageId, bytes);
        if (const auto slot = page.insert(record)) {
            writePage(pageId, bytes);
            return {pageId, *slot};
        }
    }
    if (directory.size() == MAX_DATA_PAGES) {
        throw std::overflow_error("Table heap directory is full");
    }

    directory.reserve(directory.size() + 1);
    page.initialize();
    const auto slot = page.insert(record).value();
    const auto pageId = allocatePage(bytes);
    if (pool_) {
        // Write the initialized data page before publishing its ID in the root.
        pool_->flushPage(pageId);
    }
    directory.push_back(pageId);
    writePage(rootPageId_, encodeDirectory(directory));
    return {pageId, slot};
}

std::vector<std::uint8_t> TableHeap::fetch(RID rid) const {
    requireOwnedPage(rid.pageId);
    Page bytes{};
    readPage(rid.pageId, bytes);
    const auto record = SlottedPage(bytes).getRecord(rid.slotIndex);
    return {record.begin(), record.end()};
}

bool TableHeap::erase(RID rid) {
    requireOwnedPage(rid.pageId);
    Page bytes{};
    readPage(rid.pageId, bytes);
    SlottedPage page(bytes);
    if (!page.erase(rid.slotIndex)) {
        return false;
    }
    writePage(rid.pageId, bytes);
    return true;
}

bool TableHeap::update(RID rid, std::span<const std::uint8_t> record) {
    requireOwnedPage(rid.pageId);
    Page bytes{};
    readPage(rid.pageId, bytes);
    SlottedPage page(bytes);
    if (!page.update(rid.slotIndex, record)) {
        return false;
    }
    writePage(rid.pageId, bytes);
    return true;
}

std::vector<TableHeap::Record> TableHeap::scan() const {
    const auto directory = readDirectory();
    std::vector<Record> records;
    Page bytes{};
    const SlottedPage page(bytes);
    for (const auto pageId : directory) {
        readPage(pageId, bytes);
        const auto slotCount = page.getSlotCount();
        for (std::uint16_t slot = 0; slot < slotCount; ++slot) {
            if (page.isDeleted(slot)) {
                continue;
            }
            const auto record = page.getRecord(slot);
            records.push_back({{pageId, slot}, {record.begin(), record.end()}});
        }
    }
    return records;
}

void TableHeap::requireOwnedPage(PageId page) const {
    const auto directory = readDirectory();
    if (!std::ranges::binary_search(directory, page)) {
        throw std::out_of_range("Page does not belong to this table heap");
    }
}

std::vector<PageId> TableHeap::readDirectory() const {
    Page bytes{};
    readPage(rootPageId_, bytes);
    if (!std::equal(HEAP_SIGNATURE.begin(), HEAP_SIGNATURE.end(), bytes.begin())) {
        throw std::runtime_error("Invalid table heap signature");
    }
    if (deserializeUint16(bytes.data() + VERSION_OFFSET) != HEAP_VERSION) {
        throw std::runtime_error("Unsupported table heap version");
    }
    const auto count = deserializeUint16(bytes.data() + COUNT_OFFSET);
    if (count > MAX_DATA_PAGES) {
        throw std::runtime_error("Invalid table heap directory size");
    }

    const auto allocated = pool_ ? pool_->getPageCount() : disk_->getPageCount();
    std::vector<PageId> directory;
    directory.reserve(count);
    auto previous = rootPageId_;
    for (std::size_t index = 0; index < count; ++index) {
        const auto page = deserializeUint32(bytes.data() + DIRECTORY_OFFSET + index * PAGE_ID_BYTES);
        // Allocation is append-only. Strict order excludes duplicates and the root.
        if (page <= previous || page >= allocated) {
            throw std::runtime_error("Invalid page ID in table heap directory");
        }
        directory.push_back(page);
        previous = page;
    }
    return directory;
}

void TableHeap::readPage(PageId pageId, Page& bytes) const {
    if (pool_) {
        const auto page = pool_->fetchRead(pageId);
        std::ranges::copy(page.bytes(), bytes.begin());
    } else {
        disk_->readPage(pageId, bytes.data());
    }
}

void TableHeap::writePage(PageId pageId, const Page& bytes) {
    if (pool_) {
        auto page = pool_->fetchWrite(pageId);
        std::ranges::copy(bytes, page.mutableBytes().begin());
    } else {
        disk_->writePage(pageId, bytes.data());
    }
}

PageId TableHeap::allocatePage(const Page& bytes) {
    if (pool_) {
        auto page = pool_->newPage();
        std::ranges::copy(bytes, page.mutableBytes().begin());
        return page.pageId();
    }
    const auto pageId = disk_->allocatePage();
    disk_->writePage(pageId, bytes.data());
    return pageId;
}

} // namespace minidb
