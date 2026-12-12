#include "storage/buffer_pool_manager.hpp"

#include <array>
#include <csignal>
#include <cstdlib>
#include <iostream>
#include <stdexcept>
#include <system_error>
#include <sys/resource.h>
#include <type_traits>
#include <unistd.h>
#include <utility>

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
        if (fd < 0) throw std::runtime_error("Could not create buffer pool test file");
        ::close(fd);
    }
    ~TempFile() { ::unlink(path_); }
    const char* path() const { return path_; }

private:
    char path_[32] = "/tmp/minidb-pool-XXXXXX";
};

void testFramesAndGuards() {
    static_assert(!std::is_copy_constructible_v<ReadPageGuard>);
    static_assert(!std::is_copy_constructible_v<WritePageGuard>);
    static_assert(std::is_same_v<decltype(std::declval<ReadPageGuard>().bytes()),
                                 std::span<const std::uint8_t, PAGE_SIZE>>);
    TempFile file;
    DiskManager disk(file.path());
    expectThrows<std::invalid_argument>([&] { BufferPoolManager invalid(disk, 0); }, "Zero frames accepted");
    const auto firstId = disk.allocatePage();
    std::array<std::uint8_t, PAGE_SIZE> data{};
    data.front() = 42;
    disk.writePage(firstId, data.data());

    BufferPoolManager pool(disk, 2);
    auto first = pool.fetchRead(firstId);
    auto moved = std::move(first);
    expectThrows<std::logic_error>([&] { first.bytes(); }, "Moved guard exposes bytes");
    check(moved.pageId() == firstId && moved.bytes().front() == 42, "Read page into a frame");
    auto secondPin = pool.fetchRead(firstId);
    check(secondPin.bytes().data() == moved.bytes().data(), "Hit uses the same frame");
    const auto stats = pool.stats();
    check(stats.fetchRequests == 2 && stats.hits == 1 && stats.misses == 1 && stats.diskReads == 1,
          "Fetch counters distinguish hits from DiskManager calls");

    auto allocated = pool.newPage();
    check(allocated.pageId() == 1 && allocated.bytes().front() == 0, "New page is zero-filled");
    allocated.mutableBytes().front() = 17;
    check(pool.fetchRead(allocated.pageId()).bytes().front() == 17, "Read sees buffered update");
    expectThrows<std::runtime_error>([&] { pool.newPage(); }, "Allocated with all frames pinned");
    check(disk.getPageCount() == 2 && pool.stats().diskAllocations == 1, "Exhaustion does not grow file");
    expectThrows<std::out_of_range>([&] { pool.fetchRead(2); }, "Invalid page ID accepted");
}

void testLruAndPins() {
    TempFile file;
    DiskManager disk(file.path());
    for (int index = 0; index < 4; ++index) {
        disk.allocatePage();
    }
    BufferPoolManager pool(disk, 2);
    pool.fetchRead(0);
    pool.fetchRead(1);
    pool.fetchRead(0); // Page 1 is now the oldest.
    pool.fetchRead(2);
    check(pool.flushPage(0) && !pool.flushPage(1), "LRU evicts the least recent page");
    auto pinned = pool.fetchWrite(0);
    {
        auto other = pool.fetchRead(2);
        expectThrows<std::runtime_error>([&] { pool.fetchRead(3); }, "Evicted a pinned page");
        check(pool.stats().diskReads == 3, "Exhaustion causes no DiskManager read");
    }
    auto other = pool.fetchWrite(3);
    check(!pool.flushPage(2), "Skip the oldest frame when it is pinned");
    pinned = std::move(other); // Releases page 0 and transfers the pin for page 3.
    check(pinned.pageId() == 3, "Move assignment transfers the new pin");
    pool.fetchRead(1);
    check(!pool.flushPage(0) && pool.flushPage(3), "Move assignment releases the old pin");
    check(pool.stats().diskWrites == 0, "Evicting clean pages issues no writes");
}

void testWritebackAndReopen() {
    TempFile file;
    {
        DiskManager disk(file.path());
        BufferPoolManager pool(disk, 1);
        {
            auto page = pool.newPage();
            page.mutableBytes().back() = 91;
            expectThrows<std::logic_error>([&] { pool.flushPage(0); }, "Single-page flush accepted dirty pin");
            expectThrows<std::logic_error>([&] { pool.flushAll(); }, "Full flush accepted dirty pin");
            check(pool.stats().diskWrites == 0, "Dirty pin failure made no writes");
        }
        {
            auto page = pool.newPage(); // Evicts and writes page 0.
            check(page.pageId() == 1 && page.bytes().back() == 0, "Reused frame is zero-filled");
            page.mutableBytes().front() = 37;
        }
        check(pool.stats().diskWrites == 1, "Dirty eviction wrote the victim");
        pool.flushAll();
        pool.flushAll();
        check(pool.stats().diskWrites == 2, "Flush all writes dirty pages once");
        check(pool.fetchRead(0).bytes().back() == 91, "Evicted payload is available on reload");
        {
            auto page = pool.fetchWrite(0);
            page.mutableBytes().front() = 82;
        }
        check(pool.flushPage(0), "Flush an individual resident page");
        check(pool.stats().diskWrites == 3, "Individual flush writes the dirty page");
        disk.sync();
    }
    {
        DiskManager disk(file.path());
        BufferPoolManager pool(disk, 1);
        const auto first = pool.fetchRead(0);
        check(first.bytes().front() == 82 && first.bytes().back() == 91, "Page 0 survived reopen");
    }
    DiskManager disk(file.path());
    BufferPoolManager pool(disk, 1);
    check(pool.fetchRead(1).bytes().front() == 37, "Page 1 survived reopen");
}

void testFailedReadKeepsDirtyVictim() {
    TempFile file;
    DiskManager disk(file.path());
    disk.allocatePage();
    disk.allocatePage();
    BufferPoolManager pool(disk, 1);
    {
        auto page = pool.fetchWrite(0);
        page.mutableBytes().front() = 64;
    }
    // Simulate a page truncated after opening, so page 1's read encounters EOF.
    check(::truncate(file.path(), PAGE_SIZE) == 0, "Could not inject read failure");
    expectThrows<std::runtime_error>([&] { pool.fetchRead(1); }, "Missing disk bytes were accepted");
    check(!pool.flushPage(1) && pool.stats().diskWrites == 0, "Failed replacement kept the old mapping");
    check(pool.fetchRead(0).bytes().front() == 64, "Dirty victim bytes survived the failed read");
    check(pool.flushPage(0) && pool.stats().diskWrites == 1, "Victim remained dirty");
}

void testFailedWriteKeepsDirtyVictim() {
    TempFile file;
    DiskManager disk(file.path());
    disk.allocatePage();
    disk.allocatePage();
    BufferPoolManager pool(disk, 1);
    {
        auto page = pool.fetchWrite(0);
        page.mutableBytes().front() = 71;
    }

    // Make the victim's write fail while leaving both pages readable.
    struct rlimit current{};
    check(::getrlimit(RLIMIT_FSIZE, &current) == 0, "Could not read file-size limit");
    const auto previousHandler = std::signal(SIGXFSZ, SIG_IGN);
    check(previousHandler != SIG_ERR, "Could not install file-size signal handler");
    struct RestoreLimit {
        struct rlimit limit;
        void (*handler)(int);
        ~RestoreLimit() {
            ::setrlimit(RLIMIT_FSIZE, &limit);
            std::signal(SIGXFSZ, handler);
        }
    } restore{current, previousHandler};
    current.rlim_cur = 0;
    check(::setrlimit(RLIMIT_FSIZE, &current) == 0, "Could not inject write failure");

    expectThrows<std::system_error>([&] { pool.fetchRead(1); }, "Failed eviction write was ignored");
    check(!pool.flushPage(1) && pool.stats().diskWrites == 1, "Failed eviction removed the incoming mapping");
    check(pool.fetchRead(0).bytes().front() == 71, "Failed eviction kept the resident bytes");
    expectThrows<std::runtime_error>([&] { pool.flushPage(0); }, "Failed victim was incorrectly marked clean");
    check(pool.stats().diskWrites == 2, "Victim still requires writeback");
}

} // namespace

int main() {
    try {
        testFramesAndGuards();
        testLruAndPins();
        testWritebackAndReopen();
        testFailedReadKeepsDirtyVictim();
        testFailedWriteKeepsDirtyVictim();
        std::cout << "All buffer pool tests passed\n";
        return EXIT_SUCCESS;
    } catch (const std::exception& error) {
        std::cerr << "FAILED: " << error.what() << '\n';
        return EXIT_FAILURE;
    }
}
