#include "catalog/catalog.hpp"
#include "common/serialization.hpp"
#include "storage/buffer_pool_manager.hpp"
#include "storage/slotted_page.hpp"

#include <algorithm>
#include <array>
#include <cstdlib>
#include <iostream>
#include <stdexcept>
#include <unistd.h>

namespace {

using namespace minidb;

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
        if (fd < 0) throw std::runtime_error("Could not create catalog test file");
        ::close(fd);
    }
    ~TempFile() { ::unlink(path_); }
    const char* path() const { return path_; }

private:
    char path_[32] = "/tmp/minidb-catalog-XXXXXX";
};

void testNamedTablesAfterReopen() {
    TempFile file;
    const Schema students({{"id", ColumnType::Int32}, {"name", ColumnType::Varchar}});
    const Schema readings({{"value", ColumnType::Float32}});
    const Tuple student{std::int32_t{42}, std::string("Mira")};
    const Tuple reading{1.5f};
    PageId root{};
    RID studentRid{}, readingRid{};
    {
        DiskManager disk(file.path());
        const auto raw = disk.allocatePage();
        std::array<std::uint8_t, PAGE_SIZE> bytes{};
        bytes.fill(0xA5);
        disk.writePage(raw, bytes.data());
        BufferPoolManager pool(disk, 1);
        expectThrows<std::runtime_error>([&] { Catalog::open(pool, raw); }, "Opened raw page as catalog");
        auto catalog = Catalog::create(pool);
        root = catalog.rootPageId();
        check(root == 1 && catalog.listTables().empty(), "Allocate a fresh empty catalog");
        const std::array<std::uint8_t, 12> expected{'M', 'D', 'B', 'C', 1, 0, 0, 0, 2, 0, 0, 0};
        check(std::ranges::equal(pool.fetchRead(root).bytes().first<12>(), expected), "Catalog root byte layout");
        check(std::ranges::equal(pool.fetchRead(raw).bytes(), bytes), "Catalog preserves raw pages");
        auto first = catalog.createTable("students", students);
        auto second = catalog.createTable("readings", readings);
        studentRid = first.insert(student);
        readingRid = second.insert(reading);
        const auto pages = disk.getPageCount();
        expectThrows<std::invalid_argument>([&] { catalog.createTable("students", readings); }, "Duplicate table name");
        expectThrows<std::invalid_argument>([&] { catalog.createTable("bad name", readings); }, "Invalid table name");
        expectThrows<std::invalid_argument>([&] { first.insert(reading); }, "Invalid tuple shape");
        expectThrows<std::invalid_argument>([&] { second.insert({std::int32_t{5}}); }, "Invalid tuple type");
        check(disk.getPageCount() == pages, "Rejected definitions and tuples do not allocate");
        pool.flushAll();
        disk.sync();
    }
    {
        DiskManager disk(file.path());
        BufferPoolManager pool(disk, 1);
        const auto catalog = Catalog::open(pool, root);
        const auto tables = catalog.listTables();
        check(tables.size() == 2 && tables[0].name == "students" && tables[1].name == "readings",
              "Reopen lists both named tables");
        auto first = catalog.openTable("students");
        const auto second = catalog.openTable("readings");
        check(first.definition().schema.columns() == students.columns() &&
              second.definition().schema.columns() == readings.columns(), "Reconstruct schemas");
        check(first.fetch(studentRid) == student && second.fetch(readingRid) == reading, "Fetch typed tuples");
        const auto rows = first.scan();
        check(rows.size() == 1 && rows[0].rid == studentRid && rows[0].values == student, "Typed table scan");
        expectThrows<std::out_of_range>([&] { catalog.openTable("Students"); }, "Accepted missing table");
        expectThrows<std::logic_error>([&] { first.findByKey(42); }, "Unindexed table accepted index lookup");
        check(first.update(studentRid, {std::int32_t{43}, std::string("Noor")}), "Update unindexed table");
        first.erase(studentRid);
        check(first.scan().empty(), "Delete from unindexed table");
        expectThrows<std::out_of_range>([&] { first.erase(studentRid); }, "Unindexed repeated delete");
    }
}

void testIndexedTableAfterReopen() {
    TempFile file;
    const Schema schema({{"name", ColumnType::Varchar}, {"id", ColumnType::Int32}});
    const IndexSpec index{"student_id", "id"};
    const auto row = [](std::int32_t key, std::string name) {
        return Tuple{std::move(name), key};
    };
    PageId root{}, indexPage{};
    RID first{}, second{};
    {
        DiskManager disk(file.path());
        BufferPoolManager pool(disk, 1);
        auto catalog = Catalog::create(pool);
        root = catalog.rootPageId();
        const auto pages = disk.getPageCount();
        expectThrows<std::invalid_argument>([&] {
            catalog.createTable("bad", schema, IndexSpec{"index_name", "name"});
        }, "Index accepted VARCHAR column");
        expectThrows<std::out_of_range>([&] {
            catalog.createTable("bad", schema, IndexSpec{"index_name", "missing"});
        }, "Index accepted missing column");
        check(disk.getPageCount() == pages, "Invalid index definitions do not allocate pages");
        auto students = catalog.createTable("students", schema, index);
        indexPage = students.definition().index->metadataPage;
        const auto pagesWithIndex = disk.getPageCount();
        expectThrows<std::invalid_argument>([&] { catalog.createTable("other", schema, index); },
                                            "Duplicate index name");
        check(disk.getPageCount() == pagesWithIndex, "Duplicate index name does not allocate pages");

        first = students.insert(row(-5, "first"));
        second = students.insert(row(2, "second"));
        check(students.findByKey(-5) == first && students.findByKey(2) == second, "Index maps keys to RIDs");
        const auto otherHandle = catalog.openTable("students");
        expectThrows<std::invalid_argument>([&] { students.insert(row(-5, "duplicate")); }, "Duplicate row key");
        expectThrows<std::invalid_argument>([&] { students.update(first, row(2, "duplicate")); },
                                           "Duplicate replacement key");
        expectThrows<std::invalid_argument>([&] { students.update(first, {std::int32_t{11}}); },
                                           "Malformed replacement tuple");
        expectThrows<std::length_error>([&] { students.insert(row(19, std::string(4088, 'x'))); },
                                        "Oversized insert was accepted");
        check(!students.update(first, row(21, std::string(4088, 'x'))), "Oversized update should fail");
        check(students.scan().size() == 2 && students.fetch(first) == row(-5, "first") &&
              students.findByKey(-5) == first && !students.findByKey(19) && !students.findByKey(21),
              "Rejected operations keep all rows and index entries consistent");

        check(students.update(first, row(-5, "same key")), "Update only a non-indexed field");
        check(students.findByKey(-5) == first && students.fetch(first) == row(-5, "same key"), "Keep same mapping");
        check(students.update(first, row(4, "new key")), "Change indexed key");
        check(!otherHandle.findByKey(-5) && otherHandle.findByKey(4) == first, "Replace mapping and preserve RID");
        students.erase(second);
        check(!students.findByKey(2) && students.scan().size() == 1, "Erase removes row and mapping");
        expectThrows<std::out_of_range>([&] { students.erase(second); }, "Indexed repeated delete");
        pool.flushAll();
        disk.sync();
    }
    {
        DiskManager disk(file.path());
        BufferPoolManager pool(disk, 1);
        const auto catalog = Catalog::open(pool, root);
        auto students = catalog.openTable("students");
        const auto& persisted = students.definition().index.value();
        check(persisted.name == "student_id" && persisted.column == 1 && persisted.metadataPage == indexPage,
              "Restore index name, ordinal and metadata page");
        const auto entries = students.rangeByKey(-100, 100);
        check(entries == std::vector<BPlusTree::Entry>{{4, first}} && students.fetch(first) == row(4, "new key"),
              "Reopened index and heap agree after mutations");
        expectThrows<std::out_of_range>([&] { students.fetch(second); }, "Erased row is visible after reopen");
        const auto reusedKey = students.insert(row(2, "reused key"));
        check(students.findByKey(2) == reusedKey && reusedKey != second, "Deleted key can be reused with a new RID");
    }
}

void testIndexedMutationRollbackOnPinnedPool() {
    TempFile file;
    constexpr std::int32_t leafCapacity = 408;
    constexpr std::int32_t replacementKey = leafCapacity + 1;
    PageId root{};
    RID first{}, retried{};
    {
        DiskManager disk(file.path());
        BufferPoolManager pool(disk, 4);
        auto catalog = Catalog::create(pool);
        root = catalog.rootPageId();
        auto table = catalog.createTable("items", Schema({{"id", ColumnType::Int32}}), IndexSpec{"item_id", "id"});
        const auto metadataId = table.definition().index.value().metadataPage;
        std::vector<BPlusTree::Entry> expected;
        for (std::int32_t key = 0; key < leafCapacity; ++key) {
            expected.push_back({key, table.insert({key})});
        }
        first = expected.front().rid;
        check(first.pageId == expected.back().rid.pageId, "Full index leaf fits on one heap data page");

        {
            // Keep all existing mutation pages accessible while blocking a split's allocation.
            const auto heapRoot = pool.fetchRead(table.definition().heapRoot);
            const auto data = pool.fetchRead(first.pageId);
            const auto metadata = pool.fetchRead(metadataId);
            const auto leaf = pool.fetchRead(deserializeUint32(metadata.bytes().data() + 12));
            const auto allocations = pool.stats().diskAllocations;

            expectThrows<std::runtime_error>([&] { table.insert({leafCapacity}); }, "Full leaf insert should fail");
            std::array<std::uint8_t, PAGE_SIZE> pageBytes{};
            std::ranges::copy(data.bytes(), pageBytes.begin());
            const SlottedPage page(pageBytes);
            check(page.getSlotCount() == leafCapacity + 1 && page.isDeleted(leafCapacity),
                  "Rollback tombstones the heap slot appended before the failed split");

            expectThrows<std::runtime_error>([&] { table.update(first, {replacementKey}); },
                                             "Key-changing update should fail on a full leaf");
            check(pool.stats().diskAllocations == allocations, "Pin exhaustion prevents allocation before disk I/O");
            const auto rows = table.scan();
            check(rows.size() == expected.size() && table.rangeByKey(0, replacementKey) == expected,
                  "Rollback keeps the full set of original rows and mappings");
            for (std::size_t i = 0; i < rows.size(); ++i) {
                check(rows[i].rid == expected[i].rid && rows[i].values == Tuple{expected[i].key},
                      "Rollback preserves original row values and RIDs");
            }
        }

        retried = table.insert({leafCapacity});
        check(table.update(first, {replacementKey}), "Retry key update after releasing the pins");
        pool.flushAll();
        disk.sync();
    }
    {
        DiskManager disk(file.path());
        BufferPoolManager pool(disk, 1);
        const auto table = Catalog::open(pool, root).openTable("items");
        check(!table.findByKey(0) && table.findByKey(replacementKey) == first &&
              table.fetch(first) == Tuple{replacementKey}, "Retried update and its mapping persist");
        check(table.findByKey(leafCapacity) == retried && table.fetch(retried) == Tuple{leafCapacity} &&
              table.scan().size() == leafCapacity + 1, "Retried insert persists without an extra row");
    }
}

void testCatalogGrowthAndMalformedDefinitions() {
    TempFile file;
    PageId root{};
    const auto columns = [](int count) {
        std::vector<Column> result;
        for (int index = 0; index < count; ++index) {
            result.push_back({"c" + std::to_string(index) + std::string(250, 'x'), ColumnType::Int32});
        }
        return result;
    };
    {
        DiskManager disk(file.path());
        BufferPoolManager pool(disk, 1);
        auto catalog = Catalog::create(pool);
        root = catalog.rootPageId();
        const auto pages = disk.getPageCount();
        expectThrows<std::length_error>([&] { catalog.createTable("too_wide", Schema(columns(20))); },
                                        "Accepted oversized table definition");
        check(disk.getPageCount() == pages, "Oversized table definition allocated pages");
        for (int index = 0; index < 8; ++index) {
            catalog.createTable("table_" + std::to_string(index), Schema(columns(6)));
        }
        pool.flushAll();
        disk.sync();
    }
    {
        DiskManager disk(file.path());
        BufferPoolManager pool(disk, 1);
        const auto catalog = Catalog::open(pool, root);
        const auto expected = columns(6);
        check(catalog.listTables().size() == 8, "Read all definitions after growing and reopening");
        check(catalog.openTable("table_7").definition().schema.columns() == expected, "Read schema on a later page");
        const auto definitionsRoot = deserializeUint32(pool.fetchRead(root).bytes().data() + 8);
        auto definitions = TableHeap::open(pool, definitionsRoot);
        auto rows = definitions.scan();
        check(rows.front().rid.pageId != rows.back().rid.pageId, "Definitions actually span pages");

        auto truncated = rows.front().bytes;
        truncated.pop_back();
        check(definitions.update(rows.front().rid, truncated), "Inject a truncated persisted definition");
        expectThrows<std::runtime_error>([&] { catalog.listTables(); }, "Accepted truncated persisted definition");
        check(definitions.update(rows.front().rid, rows.front().bytes), "Restore valid definition");
        {
            auto page = pool.fetchWrite(root);
            serializeUint16(2, page.mutableBytes().data() + 4);
        }
        expectThrows<std::runtime_error>([&] { Catalog::open(pool, root); }, "Accepted unknown catalog version");
    }
}

} // namespace

int main() {
    try {
        testNamedTablesAfterReopen();
        testIndexedTableAfterReopen();
        testIndexedMutationRollbackOnPinnedPool();
        testCatalogGrowthAndMalformedDefinitions();
        std::cout << "All catalog tests passed\n";
        return EXIT_SUCCESS;
    } catch (const std::exception& error) {
        std::cerr << "FAILED: " << error.what() << '\n';
        return EXIT_FAILURE;
    }
}
