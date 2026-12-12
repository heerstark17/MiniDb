#include "catalog/catalog.hpp"
#include "recovery/transaction_pages.hpp"
#include "storage/buffer_pool_manager.hpp"

#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <unistd.h>

namespace {

using namespace minidb;

class TempFile {
public:
    TempFile() {
        const auto fd = ::mkstemp(path);
        if (fd < 0) throw std::runtime_error("Cannot create transaction test file");
        ::close(fd);
    }
    ~TempFile() { ::unlink(path); }

    char path[32] = "/tmp/minidb-txn-XXXXXX";
};

void check(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

template <typename Error, typename Action>
void expectThrows(Action action, const char* message) {
    try {
        action();
    } catch (const Error&) {
        return;
    }
    throw std::runtime_error(message);
}

void testStagesEvictionFlushAndAllocation() {
    TempFile file;
    DiskManager disk(file.path);
    PageImage original{};
    original.fill(0x37);
    const auto first = disk.allocatePage();
    disk.writePage(first, original.data());
    disk.sync();
    {
        TransactionPages transaction(disk, 7);
        BufferPoolManager pool(transaction, 1);
        expectThrows<std::logic_error>([&] { BufferPoolManager second(transaction, 1); },
                                       "Transaction accepted a second pool");
        {
            auto page = pool.fetchWrite(first);
            check(page.bytes().front() == original.front(), "Unstaged reads should read committed bytes");
            page.mutableBytes().front() = 0x52;
            expectThrows<std::runtime_error>([&] { pool.newPage(); }, "Allocate with a pinned victim");
            expectThrows<std::logic_error>([&] { pool.prepareWal(); }, "Prepare WAL with live guards");
            check(pool.getPageCount() == 1, "Failed allocation consumed a page");
        }
        const auto second = pool.newPage().pageId();
        check(second == 1 && pool.getPageCount() == 2 && disk.getPageCount() == 1, "Page ID was only reserved in memory");
        check(pool.fetchRead(second).bytes().back() == 0, "Reserved page starts zero-filled");
        check(pool.fetchRead(first).bytes().front() == 0x52, "Evicted dirty page rereads its staged image");
        {
            auto page = pool.fetchWrite(second);
            page.mutableBytes().back() = 0xA1;
        }
        check(pool.flushPage(second), "Explicit flush should stage the dirty page");
        {
            auto page = pool.fetchWrite(first);
            page.mutableBytes().front() = 0x99;
        }
        const auto wal = pool.prepareWal();
        check(wal.id == 7 && wal.initialPageCount == 1 && wal.finalPageCount == 2 && wal.pages.size() == 2,
              "WAL preparation captures pages and the virtual allocation");
        check(wal.pages.at(first).front() == 0x99 && wal.pages.at(second).back() == 0xA1,
              "WAL preparation gets the newest image of each page");
        check(pool.stats().diskAllocations == 0 && pool.stats().diskWrites == 0 && pool.stats().diskReads == 1,
              "Staging operations do not count as disk I/O");
        expectThrows<std::logic_error>([&] { pool.fetchRead(first); }, "Sealed pool accepted a cache hit");
        expectThrows<std::logic_error>([&] { pool.newPage(); }, "Sealed pool allocated a page");
        expectThrows<std::logic_error>([&] { pool.prepareWal(); }, "Sealed pool prepared WAL twice");
    }
    PageImage diskPage{};
    disk.readPage(first, diskPage.data());
    check(diskPage == original && std::filesystem::file_size(file.path) == PAGE_SIZE,
          "Discarding staged writes keeps exact original bytes and length");
    TransactionPages later(disk, 8);
    BufferPoolManager next(later, 1);
    check(next.newPage().pageId() == 1, "Discarded page ID is reusable");
}

void testStagesCatalogAndIndex() {
    TempFile file;
    DiskManager disk(file.path);
    TransactionPages transaction(disk, 13);
    BufferPoolManager pool(transaction, 1);
    auto catalog = Catalog::create(pool);
    auto table = catalog.createTable("items", Schema({{"id", ColumnType::Int32}}), IndexSpec{"item_id", "id"});
    RID last{};
    for (std::int32_t key = 0; key <= 408; ++key) {
        last = table.insert({key});
    }
    const auto reopened = Catalog::open(pool, catalog.rootPageId()).openTable("items");
    check(reopened.findByKey(408) == last && reopened.fetch(last) == Tuple{std::int32_t{408}},
          "Reads see staged heap, index split, and catalog roots");
    const auto wal = pool.prepareWal();
    const auto index = table.definition().index.value().metadataPage;
    check(wal.initialPageCount == 0 && wal.finalPageCount == wal.pages.size() &&
          wal.pages.contains(catalog.rootPageId()) && wal.pages.contains(index) &&
          wal.pages.contains(table.definition().heapRoot) && wal.pages.contains(last.pageId),
          "WAL captures all allocated pages across catalog, heap and index");
    check(wal.pages.at(last.pageId) != PageImage{} && std::filesystem::file_size(file.path) == 0,
          "Heap initialized its data page in staging only");
    const auto decoded = decodeWal(encodeWal(wal));
    check(decoded.pages == wal.pages, "Catalog and index page images survive WAL encoding");
}

void testReadOnly() {
    TempFile file;
    DiskManager disk(file.path);
    auto id = disk.allocatePage();
    {
        TransactionPages transaction(disk, 18);
        BufferPoolManager pool(transaction, 1);
        pool.fetchRead(id);
        const auto wal = pool.prepareWal();
        check(wal.pages.empty() && wal.initialPageCount == wal.finalPageCount, "Read-only transaction needs no WAL");
    }
    BufferPoolManager direct(disk, 1);
    expectThrows<std::logic_error>([&] { direct.prepareWal(); }, "A direct pool cannot prepare WAL");
}

} // namespace

int main() {
    try {
        testStagesEvictionFlushAndAllocation();
        testStagesCatalogAndIndex();
        testReadOnly();
        return EXIT_SUCCESS;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return EXIT_FAILURE;
    }
}
