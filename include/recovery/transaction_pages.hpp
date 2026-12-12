#pragma once

#include "recovery/wal.hpp"

namespace minidb {

class BufferPoolManager;

// One pool can borrow this staging area. Destroy the pool, then discard this
// object to roll back. Only preparing the WAL transfers ownership of images.
class TransactionPages {
public:
    TransactionPages(DiskManager& disk, std::uint64_t transactionId);

    TransactionPages(const TransactionPages&) = delete;
    TransactionPages& operator=(const TransactionPages&) = delete;

private:
    friend class BufferPoolManager;

    PageId allocate();
    const PageImage* find(PageId pageId) const;
    void write(PageId pageId, const PageImage& bytes);

    DiskManager& disk_;
    WalTransaction wal_;
    bool attached_ = false;
    bool sealed_ = false;
};

} // namespace minidb
