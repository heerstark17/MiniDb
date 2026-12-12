#include "sql/session.hpp"

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <unistd.h>

namespace {

using namespace minidb;
using namespace minidb::sql;

class Database {
public:
    Database() {
        if (!::mkdtemp(directory)) throw std::runtime_error("mkdtemp failed");
        path = std::string(directory) + "/test.db";
    }
    ~Database() {
        ::unlink((path + ".wal").c_str());
        ::unlink((path + ".wal.tmp").c_str());
        ::unlink(path.c_str());
        ::rmdir(directory);
    }
    std::string bytes() const {
        std::ifstream input(path, std::ios::binary);
        if (!input) throw std::runtime_error("Cannot read test database");
        return {std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
    }
    char directory[32] = "/tmp/minidb-session-XXXXXX";
    std::string path;
};

void check(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

template <typename Error>
void rejects(Session& session, std::string_view query) {
    try {
        session.execute(query);
    } catch (const Error&) {
        return;
    }
    throw std::runtime_error("Unexpected success: " + std::string(query));
}

std::vector<Tuple> rows(Session& session, std::string_view query) {
    return std::get<QueryResult>(session.execute(query)).rows;
}

void testTransactions() {
    Database db;
    {
        Session session(db.path, 1);
        const auto original = db.bytes();
        session.execute("begin;");
        session.execute("CREATE TABLE items (id INT32, UNIQUE INDEX k (id))");
        session.execute("INSERT INTO items VALUES (1)");
        check(rows(session, "SELECT * FROM items WHERE id = 1") == std::vector<Tuple>{{1}}, "Read own insert");
        session.execute("ROLLBACK");
        rejects<std::out_of_range>(session, "SELECT * FROM items");
        check(db.bytes() == original, "Rollback preserves file including allocation");
        session.execute("BEGIN");
        session.execute("CREATE TABLE items (id INT32, UNIQUE INDEX k (id))");
        for (int key = 0; key < 550; ++key) {
            session.execute("INSERT INTO items VALUES (" + std::to_string(key) + ")");
        }
        session.execute("UPDATE items SET id = 700 WHERE id = 1");
        session.execute("DELETE FROM items WHERE id = 549");
        session.execute("CoMmIt;");
        const auto committed = db.bytes();
        session.execute("BEGIN");
        session.execute("DELETE FROM items WHERE id >= 0");
        check(rows(session, "SELECT * FROM items").empty(), "Read own deletes");
        session.execute("ROLLBACK");
        check(db.bytes() == committed, "Rollback restores multi-page heap and index");
        session.execute("BEGIN");
        session.execute("INSERT INTO items VALUES (901)");
        rejects<std::invalid_argument>(session, "INSERT INTO items VALUES (700)");
        rejects<std::logic_error>(session, "COMMIT");
        rejects<std::logic_error>(session, "ROLLBACK");
        session.execute("BEGIN");
        rejects<std::logic_error>(session, "BEGIN");
        session.execute("BEGIN");
        session.execute("INSERT INTO items VALUES (902)");
        rejects<std::invalid_argument>(session, "COMMIT extra");
        session.execute("BEGIN");
        session.execute("INSERT INTO items VALUES (903)");
    }
    Session reopened(db.path, 1);
    const auto scan = rows(reopened, "SELECT * FROM items");
    check(scan.size() == 549 && rows(reopened, "SELECT * FROM items WHERE id >= 0") == scan,
          "Reopened multi-page index matches heap");
    check(rows(reopened, "SELECT * FROM items WHERE id >= 549") == std::vector<Tuple>{{700}} &&
          rows(reopened, "SELECT * FROM items WHERE id = 1").empty(), "Committed and discarded keys after reopen");
}

void testPartialUpdate() {
    Database db;
    Session session(db.path, 1);
    session.execute("CREATE TABLE t (id INT32, name VARCHAR)");
    session.execute("INSERT INTO t VALUES (1, 'a')");
    session.execute("INSERT INTO t VALUES (2, 'b')");
    const auto original = db.bytes();
    // The first replacement fits, the second cannot fit on the same page.
    const auto update = "UPDATE t SET name = '" + std::string(3000, 'x') + "' WHERE id > 0";
    rejects<std::length_error>(session, update);
    check(db.bytes() == original, "Failed implicit update left partial writes");
    session.execute("BEGIN");
    session.execute("INSERT INTO t VALUES (3, 'c')");
    rejects<std::length_error>(session, update);
    check(db.bytes() == original && rows(session, "SELECT * FROM t").size() == 2,
          "Failed explicit update did not abort the whole block");
}

void testStartupReplay() {
    Database db;
    WalTransaction wal;
    {
        DiskManager disk(db.path);
        TransactionPages pages(disk, 1);
        BufferPoolManager pool(pages, 1);
        auto catalog = Catalog::create(pool);
        auto table = catalog.createTable("t", Schema({{"id", ColumnType::Int32}}), IndexSpec{"k", "id"});
        table.insert({42});
        wal = pool.prepareWal();
    }
    publishWal(db.path, wal);
    std::filesystem::resize_file(db.path, PAGE_SIZE + 10);
    Session session(db.path, 1);
    check(rows(session, "SELECT * FROM t WHERE id = 42") == std::vector<Tuple>{{42}},
          "Recover before validating page alignment");
    check(!std::filesystem::exists(db.path + ".wal") && db.bytes().size() == wal.finalPageCount * PAGE_SIZE,
          "Checkpoint retired WAL at correct length");
}

} // namespace

int main() {
    try {
        testTransactions();
        testPartialUpdate();
        testStartupReplay();
        return EXIT_SUCCESS;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return EXIT_FAILURE;
    }
}
