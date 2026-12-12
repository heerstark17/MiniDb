#pragma once

#include "sql/executor.hpp"
#include "recovery/transaction_pages.hpp"
#include "storage/buffer_pool_manager.hpp"

namespace minidb::sql {

struct StatementMetrics {
    std::uint64_t hits = 0;
    std::uint64_t misses = 0;
    std::uint64_t diskReads = 0;
    std::uint64_t pageCount = 0;
    std::vector<BufferPoolManager::FrameInfo> frames;
};

// Requires exclusive access to the database and its WAL sidecars.
// Destruction discards an active transaction.
class Session {
public:
    explicit Session(std::string path, std::size_t frames = 64);
    Result execute(std::string_view input, StatementMetrics* metrics = nullptr);
    bool inTransaction() const { return active_.has_value(); }
    std::vector<TableDefinition> listTables();
    bool requiresRecovery() const { return failed_; }

private:
    struct Transaction {
        Transaction(const std::string& path, std::size_t frames, std::uint64_t id);

        DiskManager disk;
        TransactionPages pages;
        BufferPoolManager pool;
        Catalog catalog;
    };

    void begin();
    void commit();
    void control(TransactionCommand command);

    std::string path_;
    std::size_t frames_;
    std::uint64_t nextId_ = 1;
    std::optional<Transaction> active_;
    bool failed_ = false;
};

} // namespace minidb::sql
