#include "storage/rid.hpp"
#include "storage/slotted_page.hpp"
#include "storage/tuple.hpp"

#include <array>
#include <cstdlib>
#include <iostream>
#include <stdexcept>
#include <unistd.h>

namespace {

using namespace minidb;
using Page = std::array<std::uint8_t, PAGE_SIZE>;

static_assert(RID{0, 0} == RID{0, 0});
static_assert(RID{0, 0} != RID{1, 0});
static_assert(RID{0, 0} != RID{0, 1});

void check(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

void expectMissingRecord(DiskManager& disk, RID rid, Page& pageBuffer) {
    try {
        readRecord(disk, rid, pageBuffer);
    } catch (const std::out_of_range&) {
        return;
    }
    throw std::runtime_error("Lookup accepted an address with a missing page or a missing or deleted slot");
}

void testLookupAfterReopen() {
    char path[] = "/tmp/minidb-rid-XXXXXX";
    const int fd = ::mkstemp(path);
    if (fd < 0) throw std::runtime_error("Could not create temporary file");
    ::close(fd);
    struct Cleanup {
        const char* path;
        ~Cleanup() { ::unlink(path); }
    } cleanup{path};

    const TupleLayout layout{ColumnType::Int32, ColumnType::Varchar};
    const Tuple first{std::int32_t{101}, std::string{"Heer"}};
    const Tuple second{std::int32_t{102}, std::string{"Akash"}};
    const Tuple third{std::int32_t{103}, std::string{"Noor"}};
    const Tuple updated{std::int32_t{102}, std::string{"Akash updated"}};
    const Tuple appended{std::int32_t{104}, std::string{"Mira"}};
    RID firstRid{};
    RID secondRid{};
    RID thirdRid{};
    RID appendedRid{};
    Page buffer{};

    {
        DiskManager disk(path);
        SlottedPage page(buffer);

        const auto firstPage = disk.allocatePage();
        page.initialize();
        firstRid = {firstPage, page.insert(serializeTuple(first, layout)).value()};
        secondRid = {firstPage, page.insert(serializeTuple(second, layout)).value()};
        disk.writePage(firstPage, buffer.data());

        const auto secondPage = disk.allocatePage();
        page.initialize();
        thirdRid = {secondPage, page.insert(serializeTuple(third, layout)).value()};
        disk.writePage(secondPage, buffer.data());
        disk.sync();
    }

    check(firstRid == RID{0, 0}, "First record address");
    check(secondRid == RID{0, 1}, "Second record address on the first page");
    check(thirdRid == RID{1, 0}, "First record address on the second page");

    {
        DiskManager disk(path);
        check(deserializeTuple(readRecord(disk, firstRid, buffer), layout) == first,
              "Lookup of slot zero on the first page");
        check(deserializeTuple(readRecord(disk, thirdRid, buffer), layout) == third,
              "Lookup of slot zero on the second page");
        check(deserializeTuple(readRecord(disk, secondRid, buffer), layout) == second,
              "Lookup of a nonzero slot on the first page");

        expectMissingRecord(disk, RID{2, 0}, buffer);
        expectMissingRecord(disk, RID{1, 1}, buffer);

        disk.readPage(firstRid.pageId, buffer.data());
        SlottedPage page(buffer);
        check(page.erase(firstRid.slotIndex), "Delete first RID's slot");
        check(page.update(secondRid.slotIndex, serializeTuple(updated, layout)), "Grow surviving record");
        page.compact();
        appendedRid = {firstRid.pageId, page.insert(serializeTuple(appended, layout)).value()};
        check(appendedRid == RID{firstRid.pageId, 2}, "Append without reusing the deleted RID");
        disk.writePage(firstRid.pageId, buffer.data());
        disk.sync();
    }

    {
        DiskManager disk(path);
        expectMissingRecord(disk, firstRid, buffer);
        check(deserializeTuple(readRecord(disk, secondRid, buffer), layout) == updated,
              "Surviving RID should resolve to updated bytes after reopening");
        check(deserializeTuple(readRecord(disk, appendedRid, buffer), layout) == appended,
              "Appended RID should resolve after reopening");
        check(deserializeTuple(readRecord(disk, thirdRid, buffer), layout) == third,
              "Same slot on a different page should survive deletion");
    }
}

} // namespace

int main() {
    try {
        testLookupAfterReopen();
        std::cout << "All RID tests passed\n";
        return EXIT_SUCCESS;
    } catch (const std::exception& error) {
        std::cerr << "FAILED: " << error.what() << '\n';
        return EXIT_FAILURE;
    }
}
