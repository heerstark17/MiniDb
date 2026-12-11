#include "storage/disk_manager.hpp"
#include "common/serialization.hpp"

#include <algorithm>
#include <array>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <type_traits>
#include <unistd.h>

using namespace minidb;
using Page = std::array<std::uint8_t, PAGE_SIZE>;

void check(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

template <typename Exception, typename Function>
void expectThrows(Function action, const char* message) {
    try { action(); }
    catch (const Exception&) { return; }
    throw std::runtime_error(message);
}

// Isolate test data so we never overwrite a real database.
class TempDirectory {
public:
    TempDirectory() {
        char pattern[] = "/tmp/minidb-test-XXXXXX";
    
  
        const char* path = ::mkdtemp(pattern);
        if (!path) throw std::runtime_error("mkdtemp failed");
        path_ = path;
    }
    ~TempDirectory() {
        std::error_code ignored;
        std::filesystem::remove_all(path_, ignored);
    }
    std::filesystem::path path_;
};

int main() {
    static_assert(!std::is_copy_constructible_v<DiskManager>);
    try {
        TempDirectory temp;
        const auto path = temp.path_ / "test.db";
        Page first{}, second{}, third{}, read{};
        first.fill(0xAB);
        second.fill(0xCD);
        third.fill(0xEF);
        serializeUint32(300, second.data());
        serializeUint64(0x0123456789ABCDEFULL, second.data() + PAGE_SIZE - 8);

        {
            DiskManager disk(path.string());
            check(disk.getPageCount() == 0, "New database must be empty");
            check(disk.allocatePage() == 0, "First page ID");
            check(disk.allocatePage() == 1, "Second page ID");
            check(disk.allocatePage() == 2, "Third page ID");
            check(disk.getPageCount() == 3, "Page count");
            check(std::filesystem::file_size(path) == 3 * PAGE_SIZE, "File size");
            read.fill(0xFF);
            disk.readPage(2, read.data());
            check(read == Page{}, "New page must be zero-initialized");
            std::cout << "Page allocation and initialization passed\n";

            disk.writePage(0, first.data());
            disk.writePage(1, second.data());
            disk.writePage(2, third.data());
            disk.readPage(1, read.data());
            check(read == second, "Full page round trip");
            check(deserializeUint32(read.data()) == 300, "Integer round trip");
            check(deserializeUint64(read.data() + PAGE_SIZE - 8) ==
                  0x0123456789ABCDEFULL, "Last bytes round trip");
            second[128] = 0x42;
            disk.writePage(1, second.data());
            disk.readPage(0, read.data());
            check(read == first, "Previous page changed unexpectedly");
            disk.readPage(2, read.data());
            check(read == third, "Next page changed unexpectedly");
            check(std::filesystem::file_size(path) == 3 * PAGE_SIZE, "Overwrite extended file");
            std::cout << "Page reads, writes and isolation passed\n";

            expectThrows<std::out_of_range>([&] { disk.readPage(3, read.data()); }, "Invalid read accepted");
            expectThrows<std::out_of_range>([&] { disk.writePage(3, first.data()); }, "Invalid write accepted");
            expectThrows<std::invalid_argument>([&] { disk.readPage(0, nullptr); }, "Null read accepted");
            expectThrows<std::invalid_argument>([&] { disk.writePage(0, nullptr); }, "Null write accepted");
            disk.sync();
            std::cout << "Invalid input handling and sync passed\n";
        }
        {
            DiskManager disk(path.string());
            check(disk.getPageCount() == 3, "Reopened page count");
            disk.readPage(0, read.data());
            check(read == first, "Reopened first page");
            disk.readPage(1, read.data());
            check(read == second, "Reopened updated page");
            disk.readPage(2, read.data());
            check(read == third, "Reopened last page");
            check(disk.allocatePage() == 3, "Allocation after restart");
            disk.readPage(3, read.data());
            check(read == Page{}, "New page after reopen");
            disk.sync();
            std::cout << "Persistence and allocation after reopen passed\n";
        }
        const auto broken = temp.path_ / "broken.db";
        { std::ofstream file(broken, std::ios::binary); file.put('x'); }
        expectThrows<std::runtime_error>([&] { DiskManager disk(broken.string()); }, "Unaligned file accepted");
        check(std::filesystem::file_size(broken) == 1, "Broken file was modified");
        std::cout << "Malformed file rejection passed\n";
        std::cout << "All Disk Manager tests passed\n";
        return 0;
    } catch (const std::exception& e) {
        std::cerr << "FAILED: " << e.what() << '\n';
        return 1;
    }
}

