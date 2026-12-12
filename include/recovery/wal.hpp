#pragma once

#include "storage/disk_manager.hpp"

#include <array>
#include <map>
#include <span>
#include <string>
#include <vector>

namespace minidb {

using PageImage = std::array<std::uint8_t, PAGE_SIZE>;

struct WalTransaction {
    std::uint64_t id;
    std::uint64_t initialPageCount;
    std::uint64_t finalPageCount;
    std::map<PageId, PageImage> pages;
};

std::vector<std::uint8_t> encodeWal(const WalTransaction& transaction);
WalTransaction decodeWal(std::span<const std::uint8_t> bytes);

// Optional observation points for process-termination tests.
enum class WalStep { Written, Synced, Published, PageApplied, DatabaseSynced, Retired, Checkpointed };
using WalObserver = void (*)(WalStep);

// Publishes a synced WAL. The caller owns the database path exclusively and
// must recover any existing sidecar before publishing. This does no database
// writeback. If directory sync fails, the published WAL may already exist.
void publishWal(const std::string& databasePath, const WalTransaction& transaction,
                WalObserver observe = nullptr);

// Call before opening the database. Returns true when a published log was replayed.
bool recoverWal(const std::string& databasePath, WalObserver observe = nullptr);

// Requires exclusive ownership and no open database handles. On failure,
// stop and recover before attempting further work.
void commitWal(const std::string& databasePath, const WalTransaction& transaction,
               WalObserver observe = nullptr);

} // namespace minidb
