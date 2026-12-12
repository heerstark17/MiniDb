#include "storage/rid.hpp"
#include "storage/slotted_page.hpp"

namespace minidb {

std::span<const std::uint8_t> readRecord(
    DiskManager& disk, RID rid, std::span<std::uint8_t, PAGE_SIZE> pageBuffer
) {
    disk.readPage(rid.pageId, pageBuffer.data());
    const SlottedPage page(pageBuffer);
    return page.getRecord(rid.slotIndex);
}

} // namespace minidb
