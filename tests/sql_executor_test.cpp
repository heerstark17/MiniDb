#include "sql/executor.hpp"
#include "storage/buffer_pool_manager.hpp"

#include <cstdlib>
#include <iostream>
#include <stdexcept>
#include <unistd.h>

namespace {

using namespace minidb;
using namespace minidb::sql;

class TempFile {
public:
    TempFile() {
        const int fd = ::mkstemp(path);
        if (fd < 0) throw std::runtime_error("Cannot create SQL test file");
        ::close(fd);
    }
    ~TempFile() { ::unlink(path); }

    char path[32] = "/tmp/minidb-sql-XXXXXX";
};

void check(bool passed, std::string_view message) {
    if (!passed) throw std::runtime_error(std::string(message));
}

template <typename Error>
void rejects(Catalog& catalog, std::string_view text) {
    try {
        execute(catalog, parse(text));
    } catch (const Error&) {
        return;
    }
    throw std::runtime_error("SQL should have failed: " + std::string(text));
}

std::size_t write(Catalog& catalog, std::string_view text) {
    return std::get<std::size_t>(execute(catalog, parse(text)));
}

QueryResult query(Catalog& catalog, std::string_view text) {
    return std::get<QueryResult>(execute(catalog, parse(text)));
}

void testSql() {
    TempFile file;
    PageId root{};
    {
        DiskManager disk(file.path);
        BufferPoolManager pool(disk, 1);
        auto catalog = Catalog::create(pool);
        root = catalog.rootPageId();
        write(catalog, "CREATE TABLE users (id INT32, name VARCHAR, UNIQUE INDEX users_id (id))");
        write(catalog, "CREATE TABLE readings (value FLOAT32)");
        check(write(catalog, "INSERT INTO users VALUES (2, 'O''Brien')") == 1, "INSERT should affect one row");
        write(catalog, "INSERT INTO users VALUES (10, 'Mira')");
        write(catalog, "INSERT INTO users VALUES (-6, 'Noor')");
        write(catalog, "INSERT INTO readings VALUES (-1.25)");
        write(catalog, "INSERT INTO readings VALUES (3.5)");
        const auto projected = query(catalog, "SELECT name, id, name FROM users WHERE id > 2");
        check(projected.columns == std::vector<std::string>{"name", "id", "name"} &&
              projected.rows == std::vector<Tuple>{{std::string("Mira"), 10, std::string("Mira")}},
              "Projection should preserve column order and comparisons should be numeric");
        check(query(catalog, "SELECT * FROM readings WHERE value < 0.0").rows == std::vector<Tuple>{{-1.25f}},
              "FLOAT32 comparison should use the stored value");
        check(query(catalog, "SELECT id FROM users WHERE name = 'O''Brien'").rows == std::vector<Tuple>{{2}},
              "VARCHAR comparison should use decoded literals");

        rejects<std::invalid_argument>(catalog, "CREATE TABLE users (id INT32)");
        rejects<std::invalid_argument>(catalog, "CREATE TABLE invalid (id INT32, id VARCHAR)");
        rejects<std::invalid_argument>(catalog, "INSERT INTO users VALUES (2, 'duplicate')");
        rejects<std::invalid_argument>(catalog, "INSERT INTO users VALUES (3)");
        rejects<std::invalid_argument>(catalog, "INSERT INTO readings VALUES (3)");
        rejects<std::invalid_argument>(catalog, "SELECT * FROM users WHERE id = '10'");
        rejects<std::out_of_range>(catalog, "SELECT missing FROM users");
        rejects<std::out_of_range>(catalog, "SELECT * FROM Users");
        rejects<std::invalid_argument>(catalog, "UPDATE users SET name = 1 WHERE id = 2");
        rejects<std::invalid_argument>(catalog, "UPDATE users SET id = 0 WHERE id != 0");
        rejects<std::invalid_argument>(catalog, "UPDATE users SET id = 10 WHERE id = 2");
        check(query(catalog, "SELECT id FROM users").rows.size() == 3, "Rejected writes should leave data intact");

        check(write(catalog, "UPDATE users SET name = 'Changed' WHERE id >= 2") == 2, "Update two matches");
        check(write(catalog, "UPDATE users SET id = 8 WHERE id = 2") == 1, "Replace an indexed key");
        check(write(catalog, "DELETE FROM users WHERE id < 0") == 1, "Delete a matching row");
        check(write(catalog, "DELETE FROM users WHERE id < 0") == 0, "Delete with no match");
        const auto table = catalog.openTable("users");
        check(!table.findByKey(2) && !table.findByKey(-6) && table.findByKey(8).has_value(),
              "SQL mutations should preserve the index");
        pool.flushAll();
        disk.sync();
    }
    {
        DiskManager disk(file.path);
        BufferPoolManager pool(disk, 1);
        auto catalog = Catalog::open(pool, root);
        const auto users = query(catalog, "SELECT * FROM users WHERE id = 8");
        check(users.columns == std::vector<std::string>{"id", "name"} &&
              users.rows == std::vector<Tuple>{{8, std::string("Changed")}}, "Reopen should preserve schema and writes");
        check(query(catalog, "SELECT id FROM users WHERE id = -6").rows.empty(), "Reopen should preserve delete");
        check(query(catalog, "SELECT * FROM readings WHERE value >= 0.0").rows == std::vector<Tuple>{{3.5f}},
              "Reopen should preserve the second table");
    }
}

void testIndexMatchesScan() {
    TempFile file;
    DiskManager disk(file.path);
    BufferPoolManager pool(disk, 1);
    auto catalog = Catalog::create(pool);
    write(catalog, "CREATE TABLE items (key INT32, value INT32, UNIQUE INDEX items_key (key))");
    write(catalog, "INSERT INTO items VALUES (2147483647, 1)");
    write(catalog, "INSERT INTO items VALUES (7, 2)");
    write(catalog, "INSERT INTO items VALUES (-2147483648, 3)");
    write(catalog, "INSERT INTO items VALUES (-42, 4)");
    write(catalog, "INSERT INTO items VALUES (11, 5)");
    for (const auto predicate : {
             "key = -2147483648", "key = 2147483647", "key = 8", "key <> -42",
             "key < -2147483648", "key <= -2147483648", "key > 2147483647", "key >= 2147483647",
             "key < 7", "key <= 7", "key > 7", "key >= 7", "value >= 2"
         }) {
        const auto statement = parse("SELECT value, key FROM items WHERE " + std::string(predicate));
        const auto automatic = std::get<QueryResult>(execute(catalog, statement));
        const auto scan = std::get<QueryResult>(execute(catalog, statement, SelectAccess::TableScan));
        check(automatic.columns == scan.columns && automatic.rows == scan.rows,
              "Automatic and forced scan should return identical ordered results");
    }
}

} // namespace

int main() {
    try {
        testSql();
        testIndexMatchesScan();
        return EXIT_SUCCESS;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return EXIT_FAILURE;
    }
}
