#pragma once

#include "storage/rid.hpp"

#include <cstdint>
#include <span>
#include <vector>

namespace minidb {

// A table stored in a DiskManager that must outlive the heap. Keep the root
// page ID to reopen it. Writes require an explicit DiskManager::sync().
class TableHeap {
public:
    struct Record {
        RID rid;
        std::vector<std::uint8_t> bytes;
    };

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
    TableHeap(DiskManager& disk, PageId rootPageId);
    std::vector<PageId> readDirectory() const;
    void requireOwnedPage(PageId page) const;

    DiskManager& disk_;
    PageId rootPageId_;
};

} // namespace minidb
