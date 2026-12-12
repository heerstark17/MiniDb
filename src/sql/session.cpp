#include "sql/session.hpp"

#include <filesystem>
#include <stdexcept>
#include <utility>

namespace minidb::sql {

Session::Transaction::Transaction(const std::string& path, std::size_t frames, std::uint64_t id)
    : disk(path), pages(disk, id), pool(pages, frames),
      catalog(disk.getPageCount() == 0 ? Catalog::create(pool) : Catalog::open(pool, 0)) {}

Session::Session(std::string path, std::size_t frames)
    : path_(std::move(path)), frames_(frames) {
    if (frames == 0) throw std::invalid_argument("Buffer pool capacity must be positive");
    if (std::filesystem::is_symlink(path_)) throw std::invalid_argument("Use the database's direct path");
    recoverWal(path_);
    // Bootstrap an empty catalog durably, or validate the existing root.
    begin();
    commit();
}

void Session::begin() {
    if (active_) throw std::logic_error("Transaction already active");
    active_.emplace(path_, frames_, nextId_++);
}

void Session::commit() {
    auto wal = active_->pool.prepareWal();
    // Reopen with a fresh page count and no cached frames after checkpoint.
    active_.reset();
    if (wal.pages.empty()) return;
    try {
        commitWal(path_, wal);
    } catch (const std::exception& error) {
        failed_ = true;
        throw std::runtime_error(std::string("Commit outcome uncertain. Reopen for recovery. ") + error.what());
    }
}

void Session::control(TransactionCommand command) {
    if (command == TransactionCommand::Begin) {
        begin();
        return;
    }
    if (!active_) throw std::logic_error("No active transaction");
    if (command == TransactionCommand::Commit) commit();
    else active_.reset();
}

std::vector<TableDefinition> Session::listTables() {
    if (failed_) throw std::logic_error("Reopen database for recovery");
    if (active_) return active_->catalog.listTables();
    DiskManager disk(path_);
    BufferPoolManager pool(disk, frames_);
    return Catalog::open(pool, 0).listTables();
}

Result Session::execute(std::string_view input, StatementMetrics* metrics) {
    if (failed_) throw std::logic_error("Reopen database for recovery");
    const auto before = active_ ? active_->pool.stats() : BufferPoolManager::Stats{};
    auto capture = [&] {
        if (!metrics || !active_) return;
        const auto& pool = active_->pool;
        const auto after = pool.stats();
        *metrics = {after.hits - before.hits, after.misses - before.misses,
                    after.diskReads - before.diskReads, pool.getPageCount(), pool.snapshot()};
    };
    try {
        const auto statement = parse(input);
        if (const auto* command = std::get_if<TransactionCommand>(&statement)) {
            if (*command != TransactionCommand::Begin) capture();
            control(*command);
            if (*command == TransactionCommand::Begin) capture();
            return std::size_t{0};
        }
        const bool implicit = !active_;
        if (implicit) begin();
        auto result = sql::execute(active_->catalog, statement);
        capture();
        if (implicit) commit();
        return result;
    } catch (...) {
        active_.reset();
        throw;
    }
}

} // namespace minidb::sql
