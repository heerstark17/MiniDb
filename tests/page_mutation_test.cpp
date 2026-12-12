#include "storage/slotted_page.hpp"
#include "common/serialization.hpp"

#include <algorithm>
#include <array>
#include <cstdlib>
#include <iostream>
#include <optional>
#include <random>
#include <stdexcept>
#include <vector>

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

void checkSpace(const SlottedPage& page, std::size_t contiguous, std::size_t fragmented) {
    check(page.getFreeSpace() == contiguous, "Contiguous free space");
    check(page.getFragmentedSpace() == fragmented, "Fragmented free space");
    check(page.getTotalFreeSpace() == contiguous + fragmented, "Total free space");
}

void testSpaceAccounting() {
    Page bytes{};
    SlottedPage page(bytes);
    page.initialize();
    checkSpace(page, 4092, 0);
    const std::array<std::uint8_t, 10> first{};
    const std::array<std::uint8_t, 20> second{};
    check(page.insert({}) == 0 && page.insert({}) == 1, "Empty records can share an offset");
    check(page.insert(first) == 2 && page.insert(second) == 3, "Insert live records");
    checkSpace(page, 4046, 0);
    check(page.erase(2), "Delete ten-byte record");
    checkSpace(page, 4046, 10);
    check(page.erase(3) && page.erase(0) && page.erase(1), "Delete every remaining record");
    checkSpace(page, 4046, 30);
}

void testPageValidation() {
    Page bytes{};
    SlottedPage page(bytes);
    const std::array<std::uint8_t, 4080> needsReclamation{};
    auto checkRejected = [&] {
        const auto before = bytes;
        expectThrows<std::runtime_error>([&] { page.getTotalFreeSpace(); }, "Total accepted corrupt page");
        expectThrows<std::runtime_error>([&] { page.getFragmentedSpace(); }, "Fragmentation accepted corrupt page");
        expectThrows<std::runtime_error>([&] { page.compact(); }, "Compaction accepted corrupt page");
        expectThrows<std::runtime_error>([&] { page.update(0, {}); }, "Update accepted corrupt page");
        expectThrows<std::runtime_error>([&] { page.insert(needsReclamation); }, "Insert fallback accepted corrupt page");
        check(bytes == before, "Validation changed the page");
    };
    checkRejected(); // Unformatted header.
    page.initialize();
    const std::array<std::uint8_t, 4> record{};
    check(page.insert(record) == 0 && page.insert(record) == 1, "Insert adjacent records");
    checkSpace(page, 4076, 0);
    const auto valid = bytes;
    serializeUint16(4093, bytes.data() + 4);
    checkRejected(); // Record extends past the page.
    bytes = valid;
    serializeUint16(4091, bytes.data() + 4);
    checkRejected(); // Individually valid records overlap by one byte.
    bytes = valid;
    serializeUint16(0xFFFF, bytes.data() + 8);
    checkRejected(); // Tombstone offset must be paired with zero length.
    bytes = valid;
    serializeUint16(4087, bytes.data() + 8);
    checkRejected(); // Record begins inside the contiguous free gap.
}

void testCompaction() {
    Page bytes{};
    SlottedPage page(bytes);
    page.initialize();
    const auto fresh = bytes;
    page.compact();
    check(bytes == fresh, "Compacting a fresh page should leave it intact");

    const std::array<std::uint8_t, 2> first{1, 2};
    const std::array<std::uint8_t, 3> removed{9, 9, 9};
    const std::array<std::uint8_t, 4> last{3, 4, 5, 6};
    check(page.insert(first) == 0 && page.insert(removed) == 1, "Insert two records");
    check(page.insert({}) == 2 && page.insert(last) == 3, "Insert empty and final record");
    check(page.erase(1), "Create a hole");
    const auto total = page.getTotalFreeSpace();
    page.compact();
    checkSpace(page, total, 0);
    check(page.getSlotCount() == 4 && page.isDeleted(1), "Preserve directory entries");
    check(std::ranges::equal(page.getRecord(0), first), "Preserve first record");
    check(page.getRecord(2).empty(), "Preserve live empty record");
    check(std::ranges::equal(page.getRecord(3), last), "Preserve last record");
    check(deserializeUint16(bytes.data() + 16) == 4090, "Repack last record against first");
    const auto compacted = bytes;
    page.compact();
    check(bytes == compacted, "Compaction should be byte-for-byte idempotent");

    check(page.erase(0) && page.erase(2) && page.erase(3), "Delete remaining records");
    page.compact();
    checkSpace(page, 4076, 0);
    check(page.getSlotCount() == 4 && page.isDeleted(3), "Preserve trailing tombstones");
    check(page.insert(first) == 4, "Append after compacting an all-deleted page");
}

void testUpdates() {
    Page bytes{};
    SlottedPage page(bytes);
    page.initialize();
    const std::array<std::uint8_t, 3> initial{1, 2, 3};
    const std::array<std::uint8_t, 3> sameSize{4, 5, 6};
    const std::array<std::uint8_t, 2> neighbor{7, 8};
    check(page.insert(initial) == 0 && page.insert(neighbor) == 1, "Insert two live records");
    check(page.insert(initial) == 2 && page.erase(2), "Create a tombstone and payload hole");
    check(page.update(0, sameSize), "Same-size replacement");
    check(std::ranges::equal(page.getRecord(0), sameSize), "Same-size bytes");
    check(page.update(0, page.getRecord(0).last(1)), "Shrink from an aliased span of the target");
    check(page.getRecord(0).size() == 1 && page.getRecord(0).front() == 6, "Shrunk bytes");
    check(page.update(0, page.getRecord(1)), "Grow using a neighbor's aliased span");
    check(std::ranges::equal(page.getRecord(0), neighbor), "Grown bytes");
    check(page.update(0, {}), "Shrink to an empty live record");
    check(!page.isDeleted(0) && page.getRecord(0).empty(), "Empty update preserves the RID");
    check(std::ranges::equal(page.getRecord(1), neighbor), "Neighbor survives all updates");
    check(page.getSlotCount() == 3 && page.isDeleted(2), "Updates preserve directory entries");

    const auto before = bytes;
    expectThrows<std::out_of_range>([&] { page.update(2, initial); }, "Update resurrected deleted slot");
    expectThrows<std::out_of_range>([&] { page.update(3, initial); }, "Update accepted missing slot");
    const std::array<std::uint8_t, 4079> tooLarge{};
    check(!page.update(0, tooLarge), "Reject replacement one byte beyond available space");
    check(bytes == before, "All rejected updates preserve the page exactly");
    const auto exactFit = std::span(tooLarge).first(4078);
    check(page.update(0, exactFit), "Grow to fill the page without a new slot charge");
    checkSpace(page, 0, 0);
    check(std::ranges::equal(page.getRecord(0), exactFit), "Exact-fit replacement bytes");
}

void testInsertionWithReclamation() {
    Page bytes{};
    SlottedPage page(bytes);
    page.initialize();
    std::array<std::uint8_t, 2000> removed;
    removed.fill(0xDD);
    std::array<std::uint8_t, 1800> survivor;
    survivor.fill(0x5A);
    check(page.insert(removed) == 0 && page.insert(survivor) == 1, "Fill most of the page");
    check(page.erase(0), "Create a large hole");
    checkSpace(page, 284, 2000);
    check(page.insert(page.getRecord(1)) == 2, "Reclaim space for aliased payload");
    check(page.isDeleted(0), "Insert preserves the tombstone");
    check(std::ranges::equal(page.getRecord(1), survivor), "Compaction preserves the source bytes");
    check(std::ranges::equal(page.getRecord(2), survivor), "New payload matches the original aliased bytes");
    checkSpace(page, 480, 0);

    page.initialize();
    const std::array<std::uint8_t, 4088> payload{};
    check(page.insert(payload) == 0 && page.erase(0), "Fragment a full page");
    const auto fragmented = bytes;
    check(!page.insert(std::span(payload).first(4085)), "Reject one byte over capacity");
    check(bytes == fragmented, "Failure after capacity validation preserves fragmented page");
    check(page.insert(std::span(payload).first(4084)) == 1, "Reclaim exactly enough for payload and slot");
    check(page.isDeleted(0), "Preserve the deleted first slot");
    checkSpace(page, 0, 0);

    page.initialize();
    for (std::size_t index = 0; index < 1023; ++index) {
        check(page.insert({}) == index, "Fill the directory with empty records");
    }
    check(page.erase(1022), "Delete the trailing empty record");
    const auto exhausted = bytes;
    check(!page.insert({}), "A full directory cannot reuse the trailing slot");
    check(bytes == exhausted, "Failed insertion into full directory preserves all bytes");
}

void testMutationSequence() {
    Page bytes{};
    SlottedPage page(bytes);
    page.initialize();
    using Record = std::vector<std::uint8_t>;
    std::vector<std::optional<Record>> slots;
    std::size_t liveBytes = 0;
    std::size_t contiguous = PAGE_SIZE - 4;
    std::mt19937 random(3016);

    for (int step = 0; step < 400; ++step) {
        const auto total = PAGE_SIZE - 4 - slots.size() * 4 - liveBytes;
        const auto operation = slots.empty() ? 0 : random() % 5;
        const auto index = slots.empty() ? 0 : random() % slots.size();
        const auto length = random() % 5 == 0 ? 0 : random() % 301;
        const Record record(length, static_cast<std::uint8_t>(random()));
        const auto before = bytes;

        switch (operation) {
        case 0:
        case 1: {
            const auto inserted = page.insert(record);
            const auto required = record.size() + 4;
            if (required > total) {
                check(!inserted && bytes == before, "Model rejected insertion");
                break;
            }
            check(inserted == slots.size(), "Model expected a new slot");
            contiguous = (required <= contiguous ? contiguous : total) - required;
            liveBytes += record.size();
            slots.push_back(record);
            break;
        }
        case 2:
            check(page.erase(index) == slots[index].has_value(), "Model erase result");
            if (slots[index]) {
                liveBytes -= slots[index]->size();
                slots[index].reset();
            } else {
                check(bytes == before, "Model repeated erase preserves bytes");
            }
            break;
        case 3:
            if (!slots[index]) {
                expectThrows<std::out_of_range>([&] { page.update(index, record); }, "Model rejected deleted slot");
                check(bytes == before, "Model rejected update preserves bytes");
                break;
            }
            if (record.size() > total + slots[index]->size()) {
                check(!page.update(index, record) && bytes == before, "Model rejected oversized update");
                break;
            }
            check(page.update(index, record), "Model expected update to fit");
            contiguous = total + slots[index]->size() - record.size();
            liveBytes = liveBytes - slots[index]->size() + record.size();
            slots[index] = record;
            break;
        case 4:
            page.compact();
            contiguous = total;
            break;
        }

        check(page.getSlotCount() == slots.size(), "Model slot count");
        const auto newTotal = PAGE_SIZE - 4 - slots.size() * 4 - liveBytes;
        checkSpace(page, contiguous, newTotal - contiguous);
        for (std::size_t slot = 0; slot < slots.size(); ++slot) {
            check(page.isDeleted(slot) == !slots[slot], "Model slot state");
            if (slots[slot]) {
                check(std::ranges::equal(page.getRecord(slot), *slots[slot]), "Model payload bytes");
            }
        }
    }
}

} // namespace

int main() {
    try {
        testSpaceAccounting();
        testPageValidation();
        testCompaction();
        testUpdates();
        testInsertionWithReclamation();
        testMutationSequence();
        std::cout << "All page mutation tests passed\n";
        return EXIT_SUCCESS;
    } catch (const std::exception& error) {
        std::cerr << "FAILED: " << error.what() << '\n';
        return EXIT_FAILURE;
    }
}
