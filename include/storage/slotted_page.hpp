#pragma once

#include "storage/disk_manager.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>

namespace minidb {

// A view over caller-owned page bytes. The buffer must outlive the view and
// any returned record spans. Reinitializing or reusing it invalidates them.
// Erasing a record invalidates its spans as views of a live record.
class SlottedPage {
public:
    explicit SlottedPage(std::span<std::uint8_t, PAGE_SIZE> bytes);

    static std::size_t maxRecordSize();

    void initialize();

    // Returns the zero-based slot index, or nullopt if the record cannot fit.
    // Insertion may compact the page and invalidate outstanding record spans.
    std::optional<std::uint16_t> insert(std::span<const std::uint8_t> record);

    // Throws std::out_of_range if the slot is missing or deleted.
    std::span<const std::uint8_t> getRecord(std::size_t slotIndex) const;

    // Counts allocated entries, including deleted slots.
    std::uint16_t getSlotCount() const;

    // Throws std::out_of_range for an unallocated slot.
    bool isDeleted(std::size_t slotIndex) const;

    // Returns false if already deleted. Throws for an unallocated slot.
    bool erase(std::size_t slotIndex);

    // The contiguous gap, including space available for future slot entries.
    std::size_t getFreeSpace() const;

    // Includes fragmented bytes. A new record also needs a four-byte slot.
    // Both queries validate the whole page and throw std::runtime_error on corruption.
    std::size_t getTotalFreeSpace() const;
    std::size_t getFragmentedSpace() const;

    // Reclaims fragmented bytes and invalidates outstanding record spans.
    void compact();

    // Replaces a live record in its existing slot. Returns false on insufficient
    // space and throws std::out_of_range for a missing or deleted slot.
    // A successful update invalidates outstanding record spans.
    bool update(std::size_t slotIndex, std::span<const std::uint8_t> record);

private:
    struct Header {
        std::uint16_t slotCount;
        std::uint16_t freeSpaceEnd;
    };

    struct Slot {
        std::uint16_t offset;
        std::uint16_t length;
    };

    Header readHeader() const;
    Slot readSlot(std::size_t slotIndex) const;
    Slot readSlot(const Header& header, std::size_t slotIndex) const;
    std::size_t getTotalFreeSpace(const Header& header) const;
    std::uint16_t appendRecord(const Header& header, std::span<const std::uint8_t> record);
    std::array<std::uint8_t, PAGE_SIZE> buildCompactedPage(
        const Header& header, std::optional<std::size_t> replacedSlot = std::nullopt,
        std::span<const std::uint8_t> replacement = {}
    ) const;

    std::span<std::uint8_t, PAGE_SIZE> bytes_;
};

} // namespace minidb
