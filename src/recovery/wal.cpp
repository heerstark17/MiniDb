#include "recovery/wal.hpp"
#include "common/serialization.hpp"

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <filesystem>
#include <fcntl.h>
#include <limits>
#include <stdexcept>
#include <sys/stat.h>
#include <system_error>
#include <unistd.h>
#include <utility>

namespace minidb {
namespace {

constexpr std::array<std::uint8_t, 4> WAL_TAG{'M', 'D', 'W', 'L'};
constexpr std::array<std::uint8_t, 4> COMMIT_TAG{'C', 'M', 'I', 'T'};
constexpr std::uint16_t VERSION = 1;
constexpr std::size_t HEADER_SIZE = 40;
constexpr std::size_t RECORD_SIZE = 8 + PAGE_SIZE;
constexpr std::size_t FOOTER_SIZE = 16;
constexpr std::uint64_t MAX_PAGES = static_cast<std::uint64_t>(std::numeric_limits<PageId>::max()) + 1;

std::uint32_t crc32(std::span<const std::uint8_t> bytes) {
    std::uint32_t crc = 0xFFFFFFFFu;
    for (const auto byte : bytes) {
        crc ^= byte;
        for (int bit = 0; bit < 8; ++bit) {
            const auto mask = 0u - (crc & 1u);
            crc = (crc >> 1) ^ (0xEDB88320u & mask);
        }
    }
    return ~crc;
}

void validateHeader(std::uint64_t id, std::uint64_t initial, std::uint64_t final, std::uint64_t count) {
    if (id == 0 || initial > final || final > MAX_PAGES || count == 0 || count > final ||
        count < final - initial) {
        throw std::invalid_argument("Invalid WAL transaction header");
    }
}

void validatePages(const WalTransaction& transaction) {
    validateHeader(transaction.id, transaction.initialPageCount, transaction.finalPageCount,
                   transaction.pages.size());
    auto expectedNewPage = transaction.initialPageCount;
    for (const auto& [id, image] : transaction.pages) {
        if (id >= transaction.finalPageCount) {
            throw std::invalid_argument("WAL page ID exceeds the final page count");
        }
        if (id >= transaction.initialPageCount) {
            if (id != expectedNewPage) throw std::invalid_argument("Missing allocated WAL page");
            ++expectedNewPage;
        }
    }
    if (expectedNewPage != transaction.finalPageCount) {
        throw std::invalid_argument("Missing allocated WAL page");
    }
}

[[noreturn]] void ioError(const char* action) {
    throw std::system_error(errno, std::generic_category(), action);
}

class File {
public:
    explicit File(int fd) : fd_(fd) {}
    ~File() { if (fd_ >= 0) ::close(fd_); }
    File(const File&) = delete;
    File& operator=(const File&) = delete;

    int get() const { return fd_; }

    void sync() const {
        int result;
        do { result = ::fsync(fd_); } while (result < 0 && errno == EINTR);
        if (result < 0) ioError("fsync recovery file or directory");
    }

    void close() {
        if (::close(std::exchange(fd_, -1)) < 0) ioError("close temporary WAL");
    }

private:
    int fd_;
};

void writeAll(int fd, std::span<const std::uint8_t> bytes) {
    while (!bytes.empty()) {
        const auto amount = std::min(bytes.size(), static_cast<std::size_t>(std::numeric_limits<ssize_t>::max()));
        const auto written = ::write(fd, bytes.data(), amount);
        if (written < 0 && errno == EINTR) continue;
        if (written < 0) ioError("write WAL");
        if (written == 0) throw std::runtime_error("WAL write made no progress");
        bytes = bytes.subspan(static_cast<std::size_t>(written));
    }
}

} // namespace

std::vector<std::uint8_t> encodeWal(const WalTransaction& transaction) {
    validatePages(transaction);
    if (transaction.pages.size() >
        (std::numeric_limits<std::size_t>::max() - HEADER_SIZE - FOOTER_SIZE) / RECORD_SIZE) {
        throw std::length_error("WAL is too large to serialize");
    }
    std::vector<std::uint8_t> bytes(HEADER_SIZE + transaction.pages.size() * RECORD_SIZE + FOOTER_SIZE);
    std::ranges::copy(WAL_TAG, bytes.begin());
    serializeUint16(VERSION, bytes.data() + 4);
    serializeUint64(transaction.id, bytes.data() + 8);
    serializeUint64(transaction.initialPageCount, bytes.data() + 16);
    serializeUint64(transaction.finalPageCount, bytes.data() + 24);
    serializeUint64(transaction.pages.size(), bytes.data() + 32);

    auto* record = bytes.data() + HEADER_SIZE;
    for (const auto& [id, image] : transaction.pages) {
        serializeUint32(PAGE_SIZE, record);
        serializeUint32(id, record + 4);
        std::ranges::copy(image, record + 8);
        record += RECORD_SIZE;
    }
    std::ranges::copy(COMMIT_TAG, record);
    serializeUint64(transaction.id, record + 4);
    serializeUint32(crc32(std::span(bytes).first(bytes.size() - 4)), record + 12);
    return bytes;
}

WalTransaction decodeWal(std::span<const std::uint8_t> bytes) {
    if (bytes.size() < HEADER_SIZE + FOOTER_SIZE ||
        !std::ranges::equal(WAL_TAG, bytes.first<4>()) ||
        deserializeUint16(bytes.data() + 4) != VERSION || deserializeUint16(bytes.data() + 6) != 0) {
        throw std::invalid_argument("Invalid WAL format");
    }
    WalTransaction transaction{
        deserializeUint64(bytes.data() + 8),
        deserializeUint64(bytes.data() + 16),
        deserializeUint64(bytes.data() + 24),
        {}
    };
    const auto count = deserializeUint64(bytes.data() + 32);
    validateHeader(transaction.id, transaction.initialPageCount, transaction.finalPageCount, count);
    const auto payloadSize = bytes.size() - HEADER_SIZE - FOOTER_SIZE;
    if (payloadSize % RECORD_SIZE != 0 || count != payloadSize / RECORD_SIZE) {
        throw std::invalid_argument("Invalid WAL length");
    }
    const auto footer = bytes.last<FOOTER_SIZE>();
    if (!std::ranges::equal(COMMIT_TAG, footer.first<4>()) ||
        deserializeUint64(footer.data() + 4) != transaction.id ||
        deserializeUint32(footer.data() + 12) != crc32(bytes.first(bytes.size() - 4))) {
        throw std::invalid_argument("Invalid WAL commit marker or checksum");
    }

    auto expectedNewPage = transaction.initialPageCount;
    auto* record = bytes.data() + HEADER_SIZE;
    for (std::uint64_t i = 0; i < count; ++i, record += RECORD_SIZE) {
        const auto id = deserializeUint32(record + 4);
        if (deserializeUint32(record) != PAGE_SIZE || id >= transaction.finalPageCount ||
            (!transaction.pages.empty() && id <= transaction.pages.rbegin()->first)) {
            throw std::invalid_argument("Invalid WAL page record");
        }
        if (id >= transaction.initialPageCount) {
            if (id != expectedNewPage) throw std::invalid_argument("Missing allocated WAL page");
            ++expectedNewPage;
        }
        auto page = transaction.pages.try_emplace(transaction.pages.end(), id);
        std::copy_n(record + 8, PAGE_SIZE, page->second.begin());
    }
    if (expectedNewPage != transaction.finalPageCount) {
        throw std::invalid_argument("Missing allocated WAL page");
    }
    return transaction;
}

namespace {

File openDirectory(const std::string& databasePath) {
    const std::filesystem::path path(databasePath);
    if (path.filename().empty()) throw std::invalid_argument("Missing database filename");
    const auto parent = path.has_parent_path() ? path.parent_path() : std::filesystem::path(".");
    int fd;
    do { fd = ::open(parent.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC); }
    while (fd < 0 && errno == EINTR);
    if (fd < 0) ioError("open WAL parent directory");
    return File(fd);
}

void checkpoint(const std::string& path, const WalTransaction& transaction, WalObserver observe) {
    const auto directory = openDirectory(path);
    const auto database = std::filesystem::path(path).filename().string();
    const auto name = database + ".wal";
    const int fd = ::openat(directory.get(), database.c_str(), O_RDWR | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
    if (fd < 0) ioError("open database for WAL replay");
    const File file(fd);
    struct stat info {};
    if (::fstat(fd, &info) < 0) ioError("stat database for WAL replay");
    if (!S_ISREG(info.st_mode) || info.st_size < 0 ||
        static_cast<std::uint64_t>(info.st_size) < transaction.initialPageCount * PAGE_SIZE ||
        static_cast<std::uint64_t>(info.st_size) > transaction.finalPageCount * PAGE_SIZE) {
        throw std::runtime_error("Database length outside WAL replay bounds");
    }

    // Every newly allocated page has an image, including the final page.
    // Writing the suffix also completes any interrupted file extension.
    for (const auto& [id, image] : transaction.pages) {
        const auto offset = static_cast<off_t>(id) * static_cast<off_t>(PAGE_SIZE);
        std::size_t done = 0;
        while (done < image.size()) {
            const auto n = ::pwrite(fd, image.data() + done, image.size() - done,
                                    offset + static_cast<off_t>(done));
            if (n < 0 && errno == EINTR) continue;
            if (n < 0) ioError("apply WAL page");
            if (n == 0) throw std::runtime_error("WAL replay made no progress");
            done += static_cast<std::size_t>(n);
        }
        if (observe) observe(WalStep::PageApplied);
    }
    file.sync();
    if (observe) observe(WalStep::DatabaseSynced);
    if (::unlinkat(directory.get(), name.c_str(), 0) < 0) ioError("retire WAL");
    if (observe) observe(WalStep::Retired);
    directory.sync();
    if (observe) observe(WalStep::Checkpointed);
}

WalTransaction readLog(int fd) {
    struct stat info {};
    if (::fstat(fd, &info) < 0) ioError("stat WAL");
    constexpr auto maxLength = HEADER_SIZE + MAX_PAGES * RECORD_SIZE + FOOTER_SIZE;
    if (!S_ISREG(info.st_mode) || info.st_size < 0 ||
        static_cast<std::uint64_t>(info.st_size) > maxLength || !std::in_range<std::size_t>(info.st_size)) {
        throw std::runtime_error("Invalid WAL file");
    }
    std::vector<std::uint8_t> bytes(static_cast<std::size_t>(info.st_size));
    std::size_t done = 0;
    while (done < bytes.size()) {
        const auto n = ::read(fd, bytes.data() + done, bytes.size() - done);
        if (n < 0 && errno == EINTR) continue;
        if (n < 0) ioError("read WAL");
        if (n == 0) throw std::runtime_error("Unexpected EOF reading WAL");
        done += static_cast<std::size_t>(n);
    }
    return decodeWal(bytes);
}

} // namespace

void publishWal(const std::string& databasePath, const WalTransaction& transaction, WalObserver observe) {
    const auto bytes = encodeWal(transaction);
    const auto directory = openDirectory(databasePath);
    const int dirFd = directory.get();
    const auto database = std::filesystem::path(databasePath).filename().string();
    const auto name = database + ".wal";
    const auto temporary = name + ".tmp";

    struct stat info {};
    if (::fstatat(dirFd, name.c_str(), &info, AT_SYMLINK_NOFOLLOW) == 0) {
        throw std::runtime_error("Published WAL already exists");
    }
    if (errno != ENOENT) ioError("check for existing WAL");
    if (::fstatat(dirFd, database.c_str(), &info, AT_SYMLINK_NOFOLLOW) < 0) ioError("stat WAL database");
    if (!S_ISREG(info.st_mode) || info.st_size < 0 ||
        static_cast<std::uint64_t>(info.st_size) != transaction.initialPageCount * PAGE_SIZE) {
        throw std::runtime_error("WAL database file does not match the initial page count");
    }

    int fd;
    do { fd = ::openat(dirFd, temporary.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600); }
    while (fd < 0 && errno == EINTR);
    if (fd < 0) ioError("create temporary WAL");
    File output(fd);
    try {
        writeAll(output.get(), bytes);
        if (observe) observe(WalStep::Written);
        output.sync();
        if (observe) observe(WalStep::Synced);
        output.close();
        if (::renameat(dirFd, temporary.c_str(), dirFd, name.c_str()) < 0) ioError("publish WAL");
    } catch (...) {
        ::unlinkat(dirFd, temporary.c_str(), 0);
        throw;
    }
    directory.sync();
    if (observe) observe(WalStep::Published);
}

bool recoverWal(const std::string& databasePath, WalObserver observe) {
    const auto directory = openDirectory(databasePath);
    const auto name = std::filesystem::path(databasePath).filename().string() + ".wal";
    const auto temporary = name + ".tmp";
    const int fd = ::openat(directory.get(), name.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
    if (fd < 0 && errno != ENOENT) ioError("open published WAL");
    const File log(fd);
    if (fd >= 0) {
        const auto transaction = readLog(fd);
        // The previous process may have exited between rename and directory sync.
        directory.sync();
        checkpoint(databasePath, transaction, observe);
    }
    if (::unlinkat(directory.get(), temporary.c_str(), 0) == 0) {
        directory.sync();
    } else if (errno != ENOENT) {
        ioError("discard unpublished WAL");
    }
    return fd >= 0;
}

void commitWal(const std::string& databasePath, const WalTransaction& transaction, WalObserver observe) {
    if (transaction.pages.empty() && transaction.initialPageCount == transaction.finalPageCount) return;
    publishWal(databasePath, transaction, observe);
    checkpoint(databasePath, transaction, observe);
}

} // namespace minidb
