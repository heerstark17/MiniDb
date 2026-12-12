#include "recovery/transaction_pages.hpp"

#include <limits>
#include <stdexcept>

namespace minidb {

TransactionPages::TransactionPages(DiskManager& disk, std::uint64_t transactionId)
    : disk_(disk), wal_{transactionId, disk.getPageCount(), 0, {}} {
    if (transactionId == 0) throw std::invalid_argument("Transaction ID must be nonzero");
    wal_.finalPageCount = wal_.initialPageCount;
}

PageId TransactionPages::allocate() {
    if (wal_.finalPageCount > std::numeric_limits<PageId>::max()) {
        throw std::overflow_error("Page ID space exhausted");
    }
    const auto pageId = static_cast<PageId>(wal_.finalPageCount);
    wal_.pages.try_emplace(pageId);
    ++wal_.finalPageCount;
    return pageId;
}

const PageImage* TransactionPages::find(PageId pageId) const {
    const auto page = wal_.pages.find(pageId);
    return page == wal_.pages.end() ? nullptr : &page->second;
}

void TransactionPages::write(PageId pageId, const PageImage& bytes) {
    wal_.pages.insert_or_assign(pageId, bytes);
}

} // namespace minidb
