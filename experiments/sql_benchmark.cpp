#include "sql/executor.hpp"
#include "storage/buffer_pool_manager.hpp"

#include <chrono>
#include <cstdlib>
#include <iomanip>
#include <iostream>
#include <stdexcept>
#include <unistd.h>

namespace {

using namespace minidb;
using namespace minidb::sql;

constexpr std::int32_t rowCount = 4096;
constexpr std::int32_t queryPairs = 100;
constexpr std::int32_t rangeSize = 5;

class TempFile {
public:
    TempFile() {
        const int fd = ::mkstemp(path);
        if (fd < 0) throw std::runtime_error("Cannot create benchmark database");
        ::close(fd);
    }
    ~TempFile() { ::unlink(path); }

    char path[32] = "/tmp/minidb-bench-XXXXXX";
};

PageId prepare(const char* path) {
    DiskManager disk(path);
    BufferPoolManager pool(disk, 256);
    auto catalog = Catalog::create(pool);
    auto table = catalog.createTable("samples",
        Schema({{"id", ColumnType::Int32}, {"payload", ColumnType::Varchar}}), IndexSpec{"sample_id", "id"});
    const std::string payload(96, 'x');
    for (std::int32_t i = 0; i < rowCount; ++i) {
        const auto key = (i * 977) % rowCount;
        table.insert({key, payload});
    }
    pool.flushAll();
    disk.sync();
    return catalog.rootPageId();
}

std::vector<Statement> workload() {
    std::vector<Statement> result;
    for (std::int32_t i = 0; i < queryPairs; ++i) {
        const auto key = (i * 73 + 13) % (rowCount - rangeSize + 1);
        result.push_back(parse("SELECT id, payload FROM samples WHERE id = " + std::to_string(key)));
        result.push_back(parse("SELECT id, payload FROM samples WHERE id >= " +
                               std::to_string(rowCount - rangeSize + i % rangeSize)));
    }
    return result;
}

struct Run {
    std::vector<QueryResult> results;
    BufferPoolManager::Stats before;
    BufferPoolManager::Stats after;
    double milliseconds;
};

Run measure(const char* path, PageId root, std::size_t frames, SelectAccess access,
            const std::vector<Statement>& statements) {
    DiskManager disk(path);
    BufferPoolManager pool(disk, frames);
    auto catalog = Catalog::open(pool, root);
    std::vector<QueryResult> results;
    results.reserve(statements.size());
    const auto before = pool.stats();
    const auto start = std::chrono::steady_clock::now();
    for (const auto& statement : statements) {
        results.push_back(std::get<QueryResult>(execute(catalog, statement, access)));
    }
    const auto end = std::chrono::steady_clock::now();
    const std::chrono::duration<double, std::milli> elapsed = end - start;
    return {std::move(results), before, pool.stats(), elapsed.count()};
}

void report(std::size_t frames, std::string_view plan, const Run& run) {
    std::cout << frames << '\t' << plan << '\t' << std::fixed << std::setprecision(2) << run.milliseconds
              << '\t' << run.after.fetchRequests - run.before.fetchRequests
              << '\t' << run.after.hits - run.before.hits
              << '\t' << run.after.diskReads - run.before.diskReads << '\n';
}

void compare(const Run& expected, const Run& actual) {
    if (actual.results.size() != expected.results.size()) throw std::runtime_error("Query count differs");
    for (std::size_t i = 0; i < expected.results.size(); ++i) {
        if (actual.results[i].columns != expected.results[i].columns ||
            actual.results[i].rows != expected.results[i].rows) {
            throw std::runtime_error("Scan and index results differ for query " + std::to_string(i));
        }
    }
}

} // namespace

int main() {
    try {
        TempFile file;
        const auto root = prepare(file.path);
        const auto statements = workload();
        const auto baseline = measure(file.path, root, 2, SelectAccess::TableScan, statements);
        std::size_t totalRows = 0;
        for (std::size_t i = 0; i < baseline.results.size(); ++i) {
            const auto expected = i % 2 == 0 ? 1 : rangeSize - (i / 2) % rangeSize;
            if (baseline.results[i].rows.size() != expected) throw std::runtime_error("Unexpected query cardinality");
            totalRows += expected;
        }

        std::cout << rowCount << " stored rows, " << statements.size() << " queries, "
                  << totalRows << " result rows per run\n";
        std::cout << "frames\tplan\twall_ms\tfetches\thits\tpage_reads\n";
        report(2, "scan", baseline);
        const auto smallIndex = measure(file.path, root, 2, SelectAccess::Automatic, statements);
        compare(baseline, smallIndex);
        report(2, "index", smallIndex);
        const auto largeScan = measure(file.path, root, 256, SelectAccess::TableScan, statements);
        compare(baseline, largeScan);
        report(256, "scan", largeScan);
        const auto largeIndex = measure(file.path, root, 256, SelectAccess::Automatic, statements);
        compare(baseline, largeIndex);
        report(256, "index", largeIndex);
        std::cout << "All query rows and columns matched across runs.\n";
        return EXIT_SUCCESS;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return EXIT_FAILURE;
    }
}
