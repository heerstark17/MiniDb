#include "recovery/wal.hpp"
#include "common/serialization.hpp"

#include <algorithm>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <iterator>
#include <limits>
#include <stdexcept>
#include <unistd.h>
#include <sys/wait.h>

namespace {

using namespace minidb;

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

class TempDirectory {
public:
    TempDirectory() {
        if (!::mkdtemp(path_)) throw std::runtime_error("Cannot create WAL test directory");
    }
    ~TempDirectory() {
        ::unlink(file(".wal.tmp").c_str());
        ::unlink(file(".wal").c_str());
        ::unlink(file("").c_str());
        ::rmdir(path_);
    }
    std::string file(const char* suffix) const { return std::string(path_) + "/data.db" + suffix; }

private:
    char path_[32] = "/tmp/minidb-wal-XXXXXX";
};

std::vector<std::uint8_t> readFile(const std::string& path) {
    std::ifstream input(path, std::ios::binary);
    if (!input) throw std::runtime_error("Could not open WAL test file");
    return {std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
}

WalTransaction sample() {
    WalTransaction transaction{0x0102030405060708ULL, 2, 3, {}};
    transaction.pages[0].front() = 0x21;
    transaction.pages[2].back() = 0x43;
    return transaction;
}

void testFormat() {
    const auto transaction = sample();
    const auto bytes = encodeWal(transaction);
    const std::vector<std::uint8_t> header{
        'M', 'D', 'W', 'L', 1, 0, 0, 0,
        8, 7, 6, 5, 4, 3, 2, 1,
        2, 0, 0, 0, 0, 0, 0, 0,
        3, 0, 0, 0, 0, 0, 0, 0,
        2, 0, 0, 0, 0, 0, 0, 0
    };
    check(std::equal(header.begin(), header.end(), bytes.begin()), "WAL header byte layout");
    check(bytes.size() == 40 + 2 * (8 + PAGE_SIZE) + 16, "WAL length includes both complete page records");
    check(deserializeUint32(bytes.data() + 40) == PAGE_SIZE && deserializeUint32(bytes.data() + 44) == 0 &&
          bytes[48] == 0x21 && deserializeUint32(bytes.data() + 44 + 8 + PAGE_SIZE) == 2,
          "Page records encode payload size and ascending page IDs");
    const auto footer = bytes.size() - 16;
    check(bytes[footer] == 'C' && bytes[footer + 1] == 'M' && bytes[footer + 2] == 'I' && bytes[footer + 3] == 'T' &&
          deserializeUint64(bytes.data() + footer + 4) == transaction.id, "WAL commit marker and ID");
    check(deserializeUint32(bytes.data() + footer + 12) == 0x0706E492, "Expected IEEE CRC32 for fixture bytes");
    const auto decoded = decodeWal(bytes);
    check(decoded.id == transaction.id && decoded.initialPageCount == 2 && decoded.finalPageCount == 3 &&
          decoded.pages == transaction.pages, "WAL round trip");

    const auto lastId = std::numeric_limits<PageId>::max();
    WalTransaction last{1, lastId, static_cast<std::uint64_t>(lastId) + 1, {{lastId, {}}}};
    check(decodeWal(encodeWal(last)).pages.contains(lastId), "The full PageId range is usable");
}

void testInvalidLogs() {
    const auto bytes = encodeWal(sample());
    for (const auto offset : {std::size_t{0}, std::size_t{4}, std::size_t{6}, std::size_t{32}, std::size_t{48},
                              bytes.size() - 16, bytes.size() - 12, bytes.size() - 1}) {
        auto damaged = bytes;
        damaged[offset] ^= 1;
        expectThrows<std::invalid_argument>([&] { decodeWal(damaged); }, "Corrupted WAL accepted");
    }
    for (const auto size : {std::size_t{0}, std::size_t{39}, std::size_t{40}, bytes.size() - 16, bytes.size() - 1}) {
        expectThrows<std::invalid_argument>([&] { decodeWal(std::span(bytes).first(size)); },
                                            "Truncated WAL accepted");
    }
    auto trailing = bytes;
    trailing.push_back(0);
    expectThrows<std::invalid_argument>([&] { decodeWal(trailing); }, "Trailing WAL bytes accepted");
    auto invalid = sample();
    invalid.finalPageCount = 4;
    expectThrows<std::invalid_argument>([&] { encodeWal(invalid); }, "Missing allocated page accepted");
    invalid = sample();
    invalid.pages[3] = {};
    expectThrows<std::invalid_argument>([&] { encodeWal(invalid); }, "Out-of-range WAL page accepted");
    expectThrows<std::invalid_argument>([] { encodeWal({1, 0, 0, {}}); }, "Empty transaction needs no WAL");
}

void testPublication() {
    TempDirectory dir;
    const auto transaction = sample();
    expectThrows<std::system_error>([&] { publishWal(dir.file(""), transaction); }, "Published WAL without its database");
    DiskManager disk(dir.file(""));
    disk.allocatePage();
    expectThrows<std::runtime_error>([&] { publishWal(dir.file(""), transaction); }, "Published WAL at wrong base length");
    disk.allocatePage();
    disk.sync();
    {
        std::ofstream temp(dir.file(".wal.tmp"));
        temp << "existing temporary WAL";
    }
    expectThrows<std::system_error>([&] { publishWal(dir.file(""), transaction); }, "Overwrote a stale temporary WAL");
    check(readFile(dir.file(".wal.tmp")).size() == 22, "Preserve temporary WAL on failed exclusive creation");
    check(::unlink(dir.file(".wal.tmp").c_str()) == 0, "Remove test temporary WAL");

    const auto database = readFile(dir.file(""));
    publishWal(dir.file(""), transaction);
    const auto published = readFile(dir.file(".wal"));
    check(published == encodeWal(transaction) && readFile(dir.file("")) == database,
          "Publication writes and renames the WAL while preserving database bytes");
    check(::access(dir.file(".wal.tmp").c_str(), F_OK) == -1, "Successful publication removes the temporary name");
    auto other = transaction;
    ++other.id;
    expectThrows<std::runtime_error>([&] { publishWal(dir.file(""), other); }, "Overwrote a published WAL");
    check(readFile(dir.file(".wal")) == published, "Published WAL stayed intact");
}

void interruptAt(const std::string& path, WalStep target, bool replay) {
    const auto child = ::fork();
    check(child >= 0, "fork failed");
    if (child == 0) {
        static const auto stop = target;
        const auto interrupt = [](WalStep step) {
            if (step == stop) ::_exit(73);
        };
        try {
            if (replay) recoverWal(path, interrupt);
            else commitWal(path, sample(), interrupt);
        } catch (...) {
            ::_exit(1);
        }
        ::_exit(2);
    }
    int status{};
    check(::waitpid(child, &status, 0) == child && WIFEXITED(status) && WEXITSTATUS(status) == 73,
          "Child did not reach the expected WAL interruption");
}

void testRestart() {
    for (auto step : {WalStep::Written, WalStep::Synced, WalStep::Published, WalStep::PageApplied,
                      WalStep::DatabaseSynced, WalStep::Retired, WalStep::Checkpointed}) {
        TempDirectory dir;
        const auto path = dir.file("");
        {
            DiskManager disk(path);
            disk.allocatePage();
            disk.allocatePage();
            PageImage untouched{};
            untouched.fill(37);
            disk.writePage(1, untouched.data());
            disk.sync();
        }
        auto expected = readFile(path);
        interruptAt(path, step, false);
        if (step == WalStep::Published) {
            interruptAt(path, WalStep::PageApplied, true);
            check(::truncate(path.c_str(), 2 * PAGE_SIZE + 97) == 0, "Simulate a torn extension");
            interruptAt(path, WalStep::DatabaseSynced, true);
        }
        if (step != WalStep::Written && step != WalStep::Synced) {
            expected.resize(3 * PAGE_SIZE);
            expected.front() = 0x21;
            expected.back() = 0x43;
        }
        recoverWal(path);
        check(readFile(path) == expected, "Recovery must yield the complete old or committed image");
        check(!recoverWal(path) && readFile(path) == expected, "Repeated recovery must be harmless");
        check(::access(dir.file(".wal.tmp").c_str(), F_OK) < 0, "Unpublished WAL survived recovery");
    }
}

void testDamagedPublishedWal() {
    TempDirectory dir;
    const auto path = dir.file("");
    {
        DiskManager disk(path);
        disk.allocatePage();
        disk.allocatePage();
        disk.sync();
    }
    const auto original = readFile(path);
    publishWal(path, sample());
    const auto log = dir.file(".wal");
    {
        std::fstream output(log, std::ios::binary | std::ios::in | std::ios::out);
        output.seekp(48);
        output.put('X');
    }
    expectThrows<std::invalid_argument>([&] { recoverWal(path); }, "Corrupted published WAL replayed");
    check(::truncate(log.c_str(), 10) == 0, "Truncate published WAL");
    expectThrows<std::invalid_argument>([&] { recoverWal(path); }, "Truncated published WAL replayed");
    check(readFile(path) == original && readFile(log).size() == 10, "Keep damaged WAL and original database");
}

} // namespace

int main() {
    try {
        testFormat();
        testInvalidLogs();
        testPublication();
        testRestart();
        testDamagedPublishedWal();
        return EXIT_SUCCESS;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return EXIT_FAILURE;
    }
}
