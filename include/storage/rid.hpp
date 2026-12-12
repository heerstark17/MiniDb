#pragma once

#include "storage/disk_manager.hpp"

#include <cstdint>
#include <span>

namespace minidb {

// A record address within one database file.
struct RID {
    PageId pageId;
    std::uint16_t slotIndex;

    bool operator==(const RID&) const = default;
};

// Uncached lookup for files accessed independently of a buffer pool.
// Loads the addressed page into pageBuffer and returns a view of the record.
// Consume the view before mutating, reusing or destroying the buffer. The lookup throws
// std::out_of_range if the page or slot is missing, or the slot is deleted.
std::span<const std::uint8_t> readRecord(
    DiskManager& disk, RID rid, std::span<std::uint8_t, PAGE_SIZE> pageBuffer
);

} // namespace minidb
