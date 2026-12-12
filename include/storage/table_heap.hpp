#pragma once

#include "storage/rid.hpp"

#include <array>
#include <cstdint>
#include <span>
#include <vector>

namespace minidb {

class BufferPoolManager;

// Keep the root page ID to reopen a table. The pool or disk must outlive the
// heap. For durability, flush a cached heap's pool before DiskManager::sync().
class TableHeap {
public:
    struct Record {
        RID rid;
        std::vector<std::uint8_t> bytes;
    };

    static TableHeap create(BufferPoolManager& pool);
    static TableHeap open(BufferPoolManager& pool, PageId rootPageId);

    // Uncached compatibility API for files accessed independently of a pool.
    static TableHeap create(DiskManager& disk);
    static TableHeap open(DiskManager& disk, PageId rootPageId);

    PageId rootPageId() const;

    // Throws std::length_error for an oversized record or std::overflow_error
    // when no existing page fits and the directory is full.
    RID insert(std::span<const std::uint8_t> record);

    // RID operations throw std::out_of_range for a foreign page or missing slot.
    // Fetch and update also throw for deleted records.
    std::vector<std::uint8_t> fetch(RID rid) const;
    bool erase(RID rid); // Returns false if already deleted.
    bool update(RID rid, std::span<const std::uint8_t> record); // False if it cannot fit in place.

    // Returns owned records in page ID and slot order, skipping tombstones.
    std::vector<Record> scan() const;

private:
    using Page = std::array<std::uint8_t, PAGE_SIZE>;

    TableHeap(DiskManager* disk, BufferPoolManager* pool, PageId rootPageId);
    std::vector<PageId> readDirectory() const;
    void requireOwnedPage(PageId page) const;
    void readPage(PageId pageId, Page& bytes) const;
    void writePage(PageId pageId, const Page& bytes);
    PageId allocatePage(const Page& bytes);

    DiskManager* disk_;
    BufferPoolManager* pool_;
    PageId rootPageId_;
};

} // namespace minidb
