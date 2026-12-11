#include "storage/disk_manager.hpp"

#include <array>
#include <cerrno>
#include <fcntl.h>
#include <limits>
#include <stdexcept>
#include <system_error>
#include <sys/stat.h>
#include <unistd.h>

namespace minidb {
namespace {

constexpr std::uint64_t MAX_PAGES =
    static_cast<std::uint64_t>(std::numeric_limits<PageId>::max()) + 1;
static_assert(sizeof(off_t) >= 8, "MiniDB requires 64-bit file offsets");

[[noreturn]] void throwIoError(const char* operation) {
    const int error = errno;
    throw std::system_error(error, std::generic_category(), operation);
}

off_t pageOffset(PageId pageId) {
    // Widen before multiplication to avoid 32-bit overflow.
    return static_cast<off_t>(static_cast<std::uint64_t>(pageId) * PAGE_SIZE);
}

// A successful syscall can transfer fewer bytes than requested.
void readExactly(int fd, std::uint8_t* buffer, off_t offset) {
    std::size_t done = 0;
    while (done < PAGE_SIZE) {
        const ssize_t n = ::pread(fd, buffer + done, PAGE_SIZE - done,
                                  offset + static_cast<off_t>(done));
        if (n < 0) {
            if (errno == EINTR) continue;
            throwIoError("pread");
        }
        if (n == 0) throw std::runtime_error("Unexpected EOF reading page");
        done += static_cast<std::size_t>(n);
    }
}

void writeExactly(int fd, const std::uint8_t* buffer, off_t offset) {
    std::size_t done = 0;
    while (done < PAGE_SIZE) {
        const ssize_t n = ::pwrite(fd, buffer + done, PAGE_SIZE - done,
                                   offset + static_cast<off_t>(done));
        if (n < 0) {
            if (errno == EINTR) continue;
            throwIoError("pwrite");
        }
        if (n == 0) throw std::runtime_error("pwrite made no progress");
        done += static_cast<std::size_t>(n);
    }
}

} // namespace

DiskManager::DiskManager(const std::string& filename) {
    // Do NOT use O_TRUNC: existing database contents must survive reopening.
    do {
        fd_ = ::open(filename.c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0644);
    } while (fd_ < 0 && errno == EINTR);
    if (fd_ < 0) throwIoError("open");

    try {
        struct stat info {};
        int result;
        do { result = ::fstat(fd_, &info); } while (result < 0 && errno == EINTR);
        if (result < 0) throwIoError("fstat");
        if (!S_ISREG(info.st_mode)) throw std::runtime_error("Not a regular file");
        if (info.st_size < 0 || info.st_size % static_cast<off_t>(PAGE_SIZE) != 0)
            throw std::runtime_error("Database size is not page-aligned");

        pageCount_ = static_cast<std::uint64_t>(info.st_size) / PAGE_SIZE;
        if (pageCount_ > MAX_PAGES)
            throw std::runtime_error("Database exceeds PageId address space");
    } catch (...) {
        ::close(fd_); // A failed constructor must release the descriptor.
        throw;
    }
}
DiskManager::~DiskManager() noexcept {
    // No implicit fsync: callers must explicitly check sync() for durability.
    if (fd_ >= 0) ::close(fd_); // On Linux, do not retry close() after failure.
}

void DiskManager::ensureUsable() const {
    if (!usable_) throw std::runtime_error("DiskManager unusable after I/O failure");
}

void DiskManager::validatePage(PageId pageId) const {
    ensureUsable();
    if (static_cast<std::uint64_t>(pageId) >= pageCount_)
        throw std::out_of_range("Page ID has not been allocated");
}

PageId DiskManager::allocatePage() {
    ensureUsable();
    if (pageCount_ >= MAX_PAGES) throw std::overflow_error("Page ID space exhausted");
    const auto pageId = static_cast<PageId>(pageCount_);
    const std::array<std::uint8_t, PAGE_SIZE> emptyPage{};
    try {
        writeExactly(fd_, emptyPage.data(), pageOffset(pageId));
    } catch (...) {
        // A partial write may have changed the file length. Stop further use.
        usable_ = false;
        throw;
    }
    ++pageCount_; // Only count successfully allocated pages.
    return pageId;
}

void DiskManager::readPage(PageId pageId, std::uint8_t* buffer) {
    validatePage(pageId);
    if (!buffer) throw std::invalid_argument("Null read buffer");
    readExactly(fd_, buffer, pageOffset(pageId));
}

void DiskManager::writePage(PageId pageId, const std::uint8_t* buffer) {
    validatePage(pageId);
    if (!buffer) throw std::invalid_argument("Null write buffer");
    try {
        writeExactly(fd_, buffer, pageOffset(pageId));
    } catch (...) {
        // A failed write may have partially modified a page.
        usable_ = false;
        throw;
    }
}
std::uint64_t DiskManager::getPageCount() const {
    ensureUsable();
    return pageCount_;
}

void DiskManager::sync() {
    ensureUsable();
    int result;
    do { result = ::fsync(fd_); } while (result < 0 && errno == EINTR);
    if (result < 0) {
        usable_ = false;
        throwIoError("fsync");
    }
}

} // namespace minidb

