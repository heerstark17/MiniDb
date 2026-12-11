
    
  
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

namespace minidb {

using PageId = std::uint32_t;
inline constexpr std::size_t PAGE_SIZE = 4096;


class DiskManager {
public:
    explicit DiskManager(const std::string& filename);
    ~DiskManager() noexcept;

    DiskManager(const DiskManager&) = delete;
    DiskManager& operator=(const DiskManager&) = delete;
    DiskManager(DiskManager&&) = delete;
    DiskManager& operator=(DiskManager&&) = delete;

    PageId allocatePage();

    // Caller must provide a valid buffer of at least PAGE_SIZE bytes.
    void readPage(PageId pageId, std::uint8_t* buffer);
    void writePage(PageId pageId, const std::uint8_t* buffer);

    std::uint64_t getPageCount() const;
    void sync();

private:
    int fd_ = -1;
    std::uint64_t pageCount_ = 0;
    bool usable_ = true;

    void ensureUsable() const;
    void validatePage(PageId pageId) const;
};

} // namespace minidb

