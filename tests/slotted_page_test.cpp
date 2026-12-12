#include "storage/slotted_page.hpp"
#include "common/serialization.hpp"
#include "storage/tuple.hpp"

#include <algorithm>
#include <array>
#include <cstdlib>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <unistd.h>

namespace {

using namespace minidb;
using Page = std::array<std::uint8_t, PAGE_SIZE>;

void check(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

template <typename Exception, typename Function>
void expectThrows(Function action, const char* message) {
    try {
        action();
    } catch (const Exception&) {
        return;
    }
    throw std::runtime_error(message);
}

void testLayoutAndRetrieval() {
    Page bytes;
    bytes.fill(0xFF);
    SlottedPage page(bytes);
    page.initialize();
    Page expected{};
    expected[3] = 0x10;
    check(bytes == expected, "Initialization should clear the page and encode offset 4096");
    check(page.getFreeSpace() == 4092, "Initial free space");
    expectThrows<std::out_of_range>([&] { page.getRecord(0); }, "Empty page has a slot");

    const std::array<std::uint8_t, 3> first{0xAB, 0x00, 0xCD};
    const std::array<std::uint8_t, 2> second{0x12, 0x34};
    check(page.insert(first) == 0, "First slot index");
    check(page.getFreeSpace() == 4085, "First insertion consumes seven bytes");
    check(page.insert(second) == 1, "Second slot index");
    check(page.getFreeSpace() == 4079, "Second insertion consumes six bytes");

    const std::array<std::uint8_t, 12> metadata{
        0x02, 0x00, 0xFB, 0x0F, // Count 2, free-space end 4091.
        0xFD, 0x0F, 0x03, 0x00, // Slot 0 starts at 4093, length 3.
        0xFB, 0x0F, 0x02, 0x00  // Slot 1 starts at 4091, length 2.
    };
    check(std::equal(metadata.begin(), metadata.end(), bytes.begin()), "Header and slot encoding");
    const std::array<std::uint8_t, 5> payload{0x12, 0x34, 0xAB, 0x00, 0xCD};
    check(std::equal(payload.begin(), payload.end(), bytes.end() - payload.size()),
          "Records should grow backward from the end of the page");

    const SlottedPage reopened(bytes);
    check(std::ranges::equal(reopened.getRecord(0), first), "First record retrieval");
    check(std::ranges::equal(reopened.getRecord(1), second), "Second record retrieval");
    expectThrows<std::out_of_range>([&] { reopened.getRecord(2); }, "Missing slot accepted");
    expectThrows<std::out_of_range>([&] { reopened.getRecord(65536); }, "Large slot index wrapped");
}

void testCapacity() {
    Page bytes{};
    SlottedPage page(bytes);
    page.initialize();
    const auto emptyPage = bytes;
    const std::array<std::uint8_t, 4089> tooLarge{};
    check(!page.insert(tooLarge), "Record exceeds maximum payload by one byte");
    check(bytes == emptyPage, "Rejected insertion changed the page");

    std::array<std::uint8_t, 4088> exactFit;
    exactFit.fill(0xA5);
    check(page.insert(exactFit) == 0, "Maximum-sized record should fit");
    check(page.getFreeSpace() == 0, "Exact fit should consume all free space");
    check(std::ranges::equal(page.getRecord(0), exactFit), "Exact-fit record retrieval");
    const auto fullPage = bytes;
    check(!page.insert({}), "Full page has no room for another slot");
    check(bytes == fullPage, "Rejected insertion changed the full page");

    page.initialize();
    check(page.insert(serializeTuple({}, {})) == 0, "An empty tuple should fit");
    check(page.getRecord(0).empty(), "Empty tuple retrieval");
    check(page.getFreeSpace() == 4088, "An empty record should still consume one slot");
}

void testBoundsChecks() {
    Page bytes{};
    SlottedPage page(bytes);
    expectThrows<std::runtime_error>([&] { page.getFreeSpace(); }, "Unformatted page accepted");

    page.initialize();
    serializeUint16(PAGE_SIZE + 1, bytes.data() + 2);
    expectThrows<std::runtime_error>([&] { page.insert({}); }, "Free-space end outside page accepted");

    page.initialize();
    serializeUint16(std::numeric_limits<std::uint16_t>::max(), bytes.data());
    expectThrows<std::runtime_error>([&] { page.getRecord(0); }, "Oversized slot directory accepted");

    page.initialize();
    const std::array<std::uint8_t, 1> record{42};
    check(page.insert(record) == 0, "Setup insertion");
    serializeUint16(8, bytes.data() + 4);
    expectThrows<std::runtime_error>([&] { page.getRecord(0); }, "Offset into free space accepted");

    serializeUint16(PAGE_SIZE - 1, bytes.data() + 4);
    serializeUint16(2, bytes.data() + 6);
    expectThrows<std::runtime_error>([&] { page.getRecord(0); }, "Record end outside page accepted");
}

void testLogicalDeletion() {
    Page bytes{};
    SlottedPage page(bytes);
    page.initialize();
    check(page.getSlotCount() == 0, "Fresh page slot count");

    const std::array<std::uint8_t, 2> first{0xAB, 0xCD};
    const std::array<std::uint8_t, 3> middle{0x01, 0x02, 0x03};
    check(page.insert(first) == 0, "Insert first record");
    check(page.insert(middle) == 1, "Insert middle record");
    check(page.insert({}) == 2, "Insert empty record");
    check(!page.isDeleted(0) && !page.isDeleted(1) && !page.isDeleted(2), "New slots are live");

    const auto freeSpace = page.getFreeSpace();
    auto expected = bytes;
    const std::array<std::uint8_t, 4> tombstone{0xFF, 0xFF, 0x00, 0x00};
    std::copy(tombstone.begin(), tombstone.end(), expected.begin() + 8);
    check(page.erase(1), "Delete middle record");
    check(bytes == expected, "Deletion should write only the target slot's tombstone");
    check(page.isDeleted(1), "Middle slot should be deleted");
    expectThrows<std::out_of_range>([&] { page.getRecord(1); }, "Deleted record remains readable");
    check(std::ranges::equal(page.getRecord(0), first), "First record should survive middle deletion");
    check(!page.isDeleted(2) && page.getRecord(2).empty(), "Live empty record should survive");
    check(!page.erase(1), "Repeated deletion should return false");
    expectThrows<std::out_of_range>([&] { page.erase(3); }, "Deletion accepted a missing slot");
    expectThrows<std::out_of_range>([&] { page.isDeleted(3); }, "Inspection accepted a missing slot");
    check(bytes == expected, "Rejected and repeated deletion should leave all bytes intact");

    check(page.erase(0), "Delete first record");
    check(page.erase(2), "Delete last record, with an empty payload");
    check(page.getSlotCount() == 3, "An all-deleted page should still have three allocated slots");
    check(page.getFreeSpace() == freeSpace, "Logical deletion should leave the contiguous gap intact");
    for (std::size_t index = 0; index < page.getSlotCount(); ++index) {
        check(page.isDeleted(index), "Every original slot should be deleted");
        expectThrows<std::out_of_range>([&] { page.getRecord(index); }, "Deleted slot remains readable");
    }

    check(page.insert(first) == 3, "Insertion should append even with trailing tombstones");
    check(page.isDeleted(0) && page.isDeleted(1) && page.isDeleted(2), "Stale slots should remain deleted");
    check(std::ranges::equal(page.getRecord(3), first), "Appended record should be readable");
}

void testDeletionDoesNotReclaimCapacity() {
    Page bytes{};
    SlottedPage page(bytes);
    page.initialize();
    const std::array<std::uint8_t, 4088> exactFit{};
    check(page.insert(exactFit) == 0, "Insert a full-page record");
    check(page.erase(0), "Delete full-page record");
    check(page.getFreeSpace() == 0, "Deleted payload is outside the contiguous gap");
    const auto fullPage = bytes;
    const std::array<std::uint8_t, 4085> tooLarge{};
    check(!page.insert(tooLarge), "The tombstone and new slot still count against capacity");
    check(bytes == fullPage, "Failed insert after deletion should leave the page intact");
}

void testDeletionRejectsCorruptMetadata() {
    Page bytes{};
    SlottedPage page(bytes);
    page.initialize();
    check(page.insert({}) == 0, "Insert initial live empty record");
    check(!page.isDeleted(0), "A live empty record at offset 4096 is not a tombstone");

    serializeUint16(0xFFFF, bytes.data() + 4);
    serializeUint16(1, bytes.data() + 6);
    const auto malformedTombstone = bytes;
    expectThrows<std::runtime_error>([&] { page.getRecord(0); }, "Lookup accepted malformed tombstone");
    expectThrows<std::runtime_error>([&] { page.isDeleted(0); }, "Inspection accepted malformed tombstone");
    expectThrows<std::runtime_error>([&] { page.erase(0); }, "Deletion accepted malformed tombstone");
    check(bytes == malformedTombstone, "Rejected deletion should preserve malformed slot bytes");

    serializeUint16(PAGE_SIZE, bytes.data() + 4);
    const auto invalidLiveRecord = bytes;
    expectThrows<std::runtime_error>([&] { page.erase(0); }, "Deletion accepted out-of-bounds payload");
    check(bytes == invalidLiveRecord, "Rejected deletion should preserve invalid live slot bytes");

    serializeUint16(0, bytes.data() + 2);
    const auto invalidHeader = bytes;
    expectThrows<std::runtime_error>([&] { page.erase(0); }, "Deletion accepted invalid header");
    check(bytes == invalidHeader, "Rejected deletion should preserve invalid header bytes");
}

void testTuplePersistence() {
    char path[] = "/tmp/minidb-slotted-page-XXXXXX";
    const int fd = ::mkstemp(path);
    if (fd < 0) throw std::runtime_error("Could not create temporary file");
    ::close(fd);
    struct Cleanup {
        const char* path;
        ~Cleanup() { ::unlink(path); }
    } cleanup{path};

    const TupleLayout layout{ColumnType::Int32, ColumnType::Varchar, ColumnType::Float32};
    const Tuple first{std::int32_t{101}, std::string{"Heer"}, 9.925f};
    const Tuple second{std::int32_t{-102}, std::string{"Akash"}, 9.2f};
    PageId pageId;
    {
        DiskManager disk(path);
        pageId = disk.allocatePage();
        Page bytes{};
        SlottedPage page(bytes);
        page.initialize();
        check(page.insert(serializeTuple(first, layout)) == 0, "Insert first serialized tuple");
        check(page.insert(serializeTuple(second, layout)) == 1, "Insert second serialized tuple");
        disk.writePage(pageId, bytes.data());
        disk.sync();
    }
    {
        DiskManager disk(path);
        Page bytes{};
        disk.readPage(pageId, bytes.data());
        const SlottedPage page(bytes);
        check(deserializeTuple(page.getRecord(0), layout) == first, "First tuple after reopening");
        check(deserializeTuple(page.getRecord(1), layout) == second, "Second tuple after reopening");
        check(page.getFreeSpace() == 4055, "Free space after reopening");
    }
}

} // namespace

int main() {
    try {
        testLayoutAndRetrieval();
        testCapacity();
        testBoundsChecks();
        testLogicalDeletion();
        testDeletionDoesNotReclaimCapacity();
        testDeletionRejectsCorruptMetadata();
        testTuplePersistence();
        std::cout << "All slotted page tests passed\n";
        return EXIT_SUCCESS;
    } catch (const std::exception& error) {
        std::cerr << "FAILED: " << error.what() << '\n';
        return EXIT_FAILURE;
    }
}
