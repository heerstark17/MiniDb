#include "storage/table_heap.hpp"
#include "common/serialization.hpp"
#include "storage/buffer_pool_manager.hpp"
#include "storage/slotted_page.hpp"
#include "storage/tuple.hpp"

#include <algorithm>
#include <array>
#include <cstdlib>
#include <iostream>
#include <span>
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

class TempFile {
public:
    TempFile() {
        const int fd = ::mkstemp(path_);
        if (fd < 0) throw std::runtime_error("Could not create table heap test file");
        ::close(fd);
    }
    ~TempFile() { ::unlink(path_); }
    const char* path() const { return path_; }

private:
    char path_[32] = "/tmp/minidb-heap-XXXXXX";
};

void testCreateAndOpen() {
    TempFile file;
    Page raw{}, bytes{};
    raw.fill(0xA5);
    PageId root;
    {
        DiskManager disk(file.path());
        check(disk.allocatePage() == 0, "Allocate an existing raw page");
        disk.writePage(0, raw.data());
        root = TableHeap::create(disk).rootPageId();
        check(root == 1 && disk.getPageCount() == 2, "Create allocates one fresh root");
        disk.readPage(root, bytes.data());
        const std::array<std::uint8_t, 8> header{'M', 'D', 'H', 'P', 1, 0, 0, 0};
        check(std::ranges::equal(std::span(bytes).first(8), header), "Root header bytes");
        disk.sync();
    }
    {
        DiskManager disk(file.path());
        check(TableHeap::open(disk, root).rootPageId() == root, "Reopen persisted root");
        check(disk.getPageCount() == 2, "Opening does not allocate");
        disk.readPage(0, bytes.data());
        check(bytes == raw, "Creating table leaves existing raw page intact");
        expectThrows<std::runtime_error>([&] { TableHeap::open(disk, 0); }, "Opened raw page as a root");
        expectThrows<std::out_of_range>([&] { TableHeap::open(disk, 2); }, "Opened a nonexistent root");
    }
}

void testInvalidDirectories() {
    TempFile file;
    DiskManager disk(file.path());
    const auto root = TableHeap::create(disk).rootPageId();
    const auto first = disk.allocatePage();
    const auto second = disk.allocatePage();
    Page empty{};
    disk.readPage(root, empty.data());

    auto invalid = empty;
    serializeUint16(2, invalid.data() + 4);
    disk.writePage(root, invalid.data());
    expectThrows<std::runtime_error>([&] { TableHeap::open(disk, root); }, "Opened unknown version");

    invalid = empty;
    serializeUint16(1023, invalid.data() + 6);
    disk.writePage(root, invalid.data());
    expectThrows<std::runtime_error>([&] { TableHeap::open(disk, root); }, "Opened oversized directory");

    serializeUint16(2, empty.data() + 6);
    serializeUint32(first, empty.data() + 8);
    serializeUint32(second, empty.data() + 12);
    disk.writePage(root, empty.data());
    check(TableHeap::open(disk, root).rootPageId() == root, "Open a directory of allocated pages");

    for (const auto page : {root, first, static_cast<PageId>(second + 1)}) {
        invalid = empty;
        serializeUint32(page, invalid.data() + 12);
        disk.writePage(root, invalid.data());
        expectThrows<std::runtime_error>([&] { TableHeap::open(disk, root); }, "Opened invalid page reference");
    }
}

void testHeapCrud() {
    TempFile file;
    DiskManager disk(file.path());
    auto first = TableHeap::create(disk);
    auto second = TableHeap::create(disk);
    const std::array<std::uint8_t, 4088> full{};
    const std::array<std::uint8_t, 4089> tooLarge{};
    const std::array<std::uint8_t, 3> small{1, 2, 3};
    expectThrows<std::length_error>([&] { first.insert(tooLarge); }, "Oversized record was accepted");
    check(disk.getPageCount() == 2, "Oversized insert should allocate nothing");

    const auto original = first.insert(full);
    const auto foreign = second.insert(full);
    const auto next = first.insert(small);
    check(original.pageId < foreign.pageId && foreign.pageId < next.pageId, "Data pages interleave");
    const auto empty = first.insert({});
    check(empty == RID{next.pageId, 1}, "Reuse free space in the existing page");
    check(first.fetch(empty).empty(), "Fetch a live empty record");
    const auto owned = first.fetch(next);
    check(std::ranges::equal(owned, small), "Fetch the expected bytes");

    expectThrows<std::out_of_range>([&] { first.fetch(foreign); }, "Fetch accepted a foreign RID");
    expectThrows<std::out_of_range>([&] { first.erase(foreign); }, "Erase accepted a foreign RID");
    expectThrows<std::out_of_range>([&] { first.update(foreign, small); }, "Update accepted a foreign RID");
    expectThrows<std::out_of_range>([&] { first.fetch({next.pageId, 2}); }, "Fetch accepted a missing slot");
    check(std::ranges::equal(second.fetch(foreign), full), "Foreign row survives rejected mutations");

    check(!first.update(next, full), "Oversized update should stay on the original page and fail");
    check(disk.getPageCount() == 5 && first.fetch(next) == owned, "Failed update kept the file and record intact");
    check(first.update(next, {}), "Shrink record in its existing slot");
    check(first.fetch(next).empty() && std::ranges::equal(owned, small), "Fetched bytes own their storage");
    check(first.erase(original) && !first.erase(original), "Erase once and detect repeated deletion");
    expectThrows<std::out_of_range>([&] { first.fetch(original); }, "Fetch accepted deleted RID");
    expectThrows<std::out_of_range>([&] { first.update(original, small); }, "Update resurrected deleted RID");
    const auto reclaimed = first.insert(small);
    check(reclaimed == RID{original.pageId, 1}, "Reclaim payload space without reusing the deleted slot");
    check(disk.getPageCount() == 5, "Reclaiming space should avoid allocation");
}

void testScanAfterReopening() {
    TempFile file;
    const TupleLayout layout{ColumnType::Int32, ColumnType::Varchar};
    const Tuple removed{std::int32_t{1}, std::string(2500, 'a')};
    const Tuple survivor{std::int32_t{2}, std::string(2500, 'b')};
    const Tuple updated{std::int32_t{2}, std::string("updated")};
    const Tuple other{std::int32_t{3}, std::string("other table")};
    PageId firstRoot{}, secondRoot{};
    RID deleted{}, live{}, foreign{}, empty{};
    {
        DiskManager disk(file.path());
        BufferPoolManager pool(disk, 1);
        auto first = TableHeap::create(pool);
        auto second = TableHeap::create(pool);
        firstRoot = first.rootPageId();
        secondRoot = second.rootPageId();
        check(first.scan().empty(), "An empty heap scans as empty");
        deleted = first.insert(serializeTuple(removed, layout));
        foreign = second.insert(serializeTuple(other, layout));
        live = first.insert(serializeTuple(survivor, layout));
        check(deleted.pageId < foreign.pageId && foreign.pageId < live.pageId, "Interleaved allocations");
        check(first.erase(deleted), "Persist deletion");
        check(first.update(live, serializeTuple(updated, layout)), "Persist update in existing slot");
        empty = first.insert({});
        check(empty == RID{deleted.pageId, 1}, "Use the earlier page's remaining contiguous space");
        pool.flushAll();
        disk.sync();
    }
    {
        DiskManager disk(file.path());
        BufferPoolManager pool(disk, 1);
        auto first = TableHeap::open(pool, firstRoot);
        const auto second = TableHeap::open(pool, secondRoot);
        const auto rows = first.scan();
        check(rows.size() == 2, "Scan both owned pages and skip deleted slots");
        check(rows[0].rid == empty && rows[0].bytes.empty(), "Scan preserves an empty record");
        check(rows[1].rid == live && deserializeTuple(rows[1].bytes, layout) == updated,
              "Scan preserves the updated RID and tuple");
        const auto otherRows = second.scan();
        check(otherRows.size() == 1 && otherRows[0].rid == foreign &&
              deserializeTuple(otherRows[0].bytes, layout) == other, "Other table scans independently");
        expectThrows<std::out_of_range>([&] { first.fetch(deleted); }, "Deleted RID worked after reopen");
        expectThrows<std::out_of_range>([&] { first.fetch(foreign); }, "Foreign RID worked after reopen");
        check(first.erase(live), "Erase a record after reopening");
        check(deserializeTuple(rows[1].bytes, layout) == updated, "Scan owns its bytes across later writes");
        check(pool.stats().diskReads > 0 && pool.stats().diskWrites == 0, "Erase stays dirty in the pool");
        pool.flushAll();
        check(pool.stats().diskWrites == 1, "Flush writes the erased record's page");
        disk.sync();
    }
}

void testCachedFetchMetrics() {
    TempFile file;
    const std::array<std::uint8_t, 3> record{7, 8, 9};
    PageId root{};
    RID rid{};
    {
        DiskManager disk(file.path());
        BufferPoolManager pool(disk, 2);
        auto heap = TableHeap::create(pool);
        root = heap.rootPageId();
        rid = heap.insert(record);
        pool.flushAll();
        disk.sync();
    }
    {
        DiskManager disk(file.path());
        BufferPoolManager pool(disk, 2);
        const auto heap = TableHeap::open(pool, root); // Loads the root.
        for (int request = 0; request < 3; ++request) {
            check(std::ranges::equal(heap.fetch(rid), record), "Cached fetch returns persisted data");
        }
        const auto stats = pool.stats();
        check(stats.fetchRequests == 7 && stats.hits == 5 && stats.misses == 2 && stats.diskReads == 2,
              "Open and three heap fetches should read only the root and data page once each");
    }
}

void testDirectoryCapacity() {
    TempFile file;
    DiskManager disk(file.path());
    const auto root = TableHeap::create(disk).rootPageId();
    Page directory{}, data{};
    disk.readPage(root, directory.data());
    const std::array<std::uint8_t, 4088> full{};
    SlottedPage page(data);
    page.initialize();
    check(page.insert(full) == 0, "Prepare a full data page");
    // Build a valid full directory without doing quadratic first-fit inserts.
    constexpr std::uint16_t capacity = 1022;
    serializeUint16(capacity, directory.data() + 6);
    for (std::size_t index = 0; index < capacity; ++index) {
        const auto pageId = disk.allocatePage();
        disk.writePage(pageId, data.data());
        serializeUint32(pageId, directory.data() + 8 + index * 4);
    }
    disk.writePage(root, directory.data());
    auto heap = TableHeap::open(disk, root);
    const auto count = disk.getPageCount();
    expectThrows<std::overflow_error>([&] { heap.insert({}); }, "Full directory allowed growth");
    check(disk.getPageCount() == count, "Overflow should allocate nothing");
    Page after{};
    disk.readPage(root, after.data());
    check(after == directory, "Overflow should preserve the directory exactly");

    const auto lastPage = static_cast<PageId>(count - 1);
    check(heap.erase({lastPage, 0}), "Delete from the final directory entry");
    check(heap.insert({}) == RID{lastPage, 1}, "Full directory can still use an existing page");
    check(disk.getPageCount() == count, "In-place insert should not grow the file");
}

} // namespace

int main() {
    try {
        testCreateAndOpen();
        testInvalidDirectories();
        testHeapCrud();
        testScanAfterReopening();
        testCachedFetchMetrics();
        testDirectoryCapacity();
        std::cout << "All table heap tests passed\n";
        return EXIT_SUCCESS;
    } catch (const std::exception& error) {
        std::cerr << "FAILED: " << error.what() << '\n';
        return EXIT_FAILURE;
    }
}
