#include "storage/slotted_page.hpp"
#include "common/serialization.hpp"

#include <algorithm>
#include <bitset>
#include <cstring>
#include <stdexcept>

namespace minidb {
namespace {

constexpr std::size_t SLOT_COUNT_OFFSET = 0;
constexpr std::size_t FREE_SPACE_END_OFFSET = 2;
constexpr std::size_t HEADER_SIZE = 4;
constexpr std::size_t SLOT_LENGTH_OFFSET = 2;
constexpr std::size_t SLOT_SIZE = 4;
constexpr std::uint16_t TOMBSTONE_OFFSET = 0xFFFF;

// Even a live empty record at the end of the page needs a distinct offset.
static_assert(PAGE_SIZE < TOMBSTONE_OFFSET);

// This is also the directory end when index is the current slot count.
constexpr std::size_t slotOffset(std::size_t index) {
    return HEADER_SIZE + index * SLOT_SIZE;
}

} // namespace

SlottedPage::SlottedPage(std::span<std::uint8_t, PAGE_SIZE> bytes)
    : bytes_(bytes) {}

std::size_t SlottedPage::maxRecordSize() {
    return PAGE_SIZE - HEADER_SIZE - SLOT_SIZE;
}

void SlottedPage::initialize() {
    std::fill(bytes_.begin(), bytes_.end(), std::uint8_t{0});
    serializeUint16(static_cast<std::uint16_t>(PAGE_SIZE),
                    bytes_.data() + FREE_SPACE_END_OFFSET);
}

SlottedPage::Header SlottedPage::readHeader() const {
    const Header header{
        deserializeUint16(bytes_.data() + SLOT_COUNT_OFFSET),
        deserializeUint16(bytes_.data() + FREE_SPACE_END_OFFSET)
    };
    if (header.freeSpaceEnd > PAGE_SIZE ||
        slotOffset(header.slotCount) > header.freeSpaceEnd) {
        throw std::runtime_error("Invalid slotted page header");
    }
    return header;
}

std::size_t SlottedPage::getFreeSpace() const {
    const auto header = readHeader();
    return header.freeSpaceEnd - slotOffset(header.slotCount);
}

std::size_t SlottedPage::getTotalFreeSpace() const {
    return getTotalFreeSpace(readHeader());
}

std::size_t SlottedPage::getFragmentedSpace() const {
    const auto header = readHeader();
    const auto contiguous = header.freeSpaceEnd - slotOffset(header.slotCount);
    return getTotalFreeSpace(header) - contiguous;
}

std::size_t SlottedPage::getTotalFreeSpace(const Header& header) const {
    std::bitset<PAGE_SIZE> occupied;
    std::size_t liveBytes = 0;
    for (std::size_t index = 0; index < header.slotCount; ++index) {
        const auto slot = readSlot(header, index);
        if (slot.offset == TOMBSTONE_OFFSET) {
            continue;
        }
        const std::size_t end = slot.offset + slot.length;
        for (std::size_t offset = slot.offset; offset < end; ++offset) {
            if (occupied.test(offset)) {
                throw std::runtime_error("Overlapping slotted page records");
            }
            occupied.set(offset);
        }
        liveBytes += slot.length;
    }
    return PAGE_SIZE - slotOffset(header.slotCount) - liveBytes;
}

void SlottedPage::compact() {
    const auto header = readHeader();
    getTotalFreeSpace(header); // Validate every slot before rebuilding.
    const auto rebuilt = buildCompactedPage(header);
    std::ranges::copy(rebuilt, bytes_.begin());
}

bool SlottedPage::update(std::size_t slotIndex, std::span<const std::uint8_t> record) {
    const auto header = readHeader();
    const auto oldSlot = readSlot(header, slotIndex);
    if (oldSlot.offset == TOMBSTONE_OFFSET) {
        throw std::out_of_range("Slot has been deleted");
    }
    const auto totalFree = getTotalFreeSpace(header);
    if (record.size() > totalFree + oldSlot.length) {
        return false;
    }

    const auto rebuilt = buildCompactedPage(header, slotIndex, record);
    std::ranges::copy(rebuilt, bytes_.begin());
    return true;
}

std::array<std::uint8_t, PAGE_SIZE> SlottedPage::buildCompactedPage(
    const Header& header, std::optional<std::size_t> replacedSlot,
    std::span<const std::uint8_t> replacement
) const {
    std::array<std::uint8_t, PAGE_SIZE> rebuilt{};
    std::copy_n(bytes_.data(), slotOffset(header.slotCount), rebuilt.data());
    std::size_t freeSpaceEnd = PAGE_SIZE;
    for (std::size_t index = 0; index < header.slotCount; ++index) {
        const auto slot = readSlot(header, index);
        if (slot.offset == TOMBSTONE_OFFSET) {
            continue;
        }
        const std::span<const std::uint8_t> record = index == replacedSlot
            ? replacement : bytes_.subspan(slot.offset, slot.length);
        freeSpaceEnd -= record.size();
        std::ranges::copy(record, rebuilt.begin() + freeSpaceEnd);
        auto* entry = rebuilt.data() + slotOffset(index);
        serializeUint16(static_cast<std::uint16_t>(freeSpaceEnd), entry);
        serializeUint16(static_cast<std::uint16_t>(record.size()), entry + SLOT_LENGTH_OFFSET);
    }
    serializeUint16(static_cast<std::uint16_t>(freeSpaceEnd), rebuilt.data() + FREE_SPACE_END_OFFSET);
    return rebuilt;
}

std::optional<std::uint16_t> SlottedPage::insert(
    std::span<const std::uint8_t> record
) {
    const auto header = readHeader();
    if (record.size() > maxRecordSize()) {
        return std::nullopt;
    }
    const auto required = record.size() + SLOT_SIZE;
    const auto contiguous = header.freeSpaceEnd - slotOffset(header.slotCount);
    if (required <= contiguous) {
        return appendRecord(header, record);
    }
    if (required > getTotalFreeSpace(header)) {
        return std::nullopt;
    }

    auto rebuilt = buildCompactedPage(header);
    SlottedPage compacted(rebuilt);
    const auto index = compacted.appendRecord(compacted.readHeader(), record);
    std::ranges::copy(rebuilt, bytes_.begin());
    return index;
}

std::uint16_t SlottedPage::appendRecord(
    const Header& header, std::span<const std::uint8_t> record
) {
    const auto directoryEnd = slotOffset(header.slotCount);
    const auto recordOffset = header.freeSpaceEnd - record.size();
    // An empty span may have a null data pointer. memmove supports a record
    // sourced from the same buffer, even if the byte ranges overlap.
    if (!record.empty()) {
        std::memmove(bytes_.data() + recordOffset, record.data(), record.size());
    }

    auto* slot = bytes_.data() + directoryEnd;
    serializeUint16(static_cast<std::uint16_t>(recordOffset), slot);
    serializeUint16(static_cast<std::uint16_t>(record.size()), slot + SLOT_LENGTH_OFFSET);
    serializeUint16(static_cast<std::uint16_t>(recordOffset),
                    bytes_.data() + FREE_SPACE_END_OFFSET);
    serializeUint16(static_cast<std::uint16_t>(header.slotCount + 1),
                    bytes_.data() + SLOT_COUNT_OFFSET);
    return header.slotCount;
}

SlottedPage::Slot SlottedPage::readSlot(std::size_t slotIndex) const {
    return readSlot(readHeader(), slotIndex);
}

SlottedPage::Slot SlottedPage::readSlot(const Header& header, std::size_t slotIndex) const {
    if (slotIndex >= header.slotCount) {
        throw std::out_of_range("Slot index has not been allocated");
    }

    const auto* entry = bytes_.data() + slotOffset(slotIndex);
    const Slot slot{deserializeUint16(entry), deserializeUint16(entry + SLOT_LENGTH_OFFSET)};
    if (slot.offset == TOMBSTONE_OFFSET && slot.length == 0) {
        return slot;
    }
    if (slot.offset < header.freeSpaceEnd || slot.offset > PAGE_SIZE ||
        slot.length > PAGE_SIZE - slot.offset) {
        throw std::runtime_error("Invalid slotted page record bounds");
    }
    return slot;
}

std::span<const std::uint8_t> SlottedPage::getRecord(std::size_t slotIndex) const {
    const auto slot = readSlot(slotIndex);
    if (slot.offset == TOMBSTONE_OFFSET) {
        throw std::out_of_range("Slot has been deleted");
    }
    return bytes_.subspan(slot.offset, slot.length);
}

std::uint16_t SlottedPage::getSlotCount() const {
    return readHeader().slotCount;
}

bool SlottedPage::isDeleted(std::size_t slotIndex) const {
    return readSlot(slotIndex).offset == TOMBSTONE_OFFSET;
}

bool SlottedPage::erase(std::size_t slotIndex) {
    if (isDeleted(slotIndex)) {
        return false;
    }

    auto* entry = bytes_.data() + slotOffset(slotIndex);
    serializeUint16(TOMBSTONE_OFFSET, entry);
    serializeUint16(0, entry + SLOT_LENGTH_OFFSET);
    return true;
}

} // namespace minidb
