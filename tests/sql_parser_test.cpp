#include "sql/parser.hpp"

#include <cstdlib>
#include <iostream>
#include <limits>
#include <stdexcept>

namespace {

using namespace minidb;
using namespace minidb::sql;

void check(bool passed, std::string_view message) {
    if (!passed) throw std::runtime_error(std::string(message));
}

void testStatements() {
    const auto create = std::get<CreateTable>(
        parse("cReAtE TABLE Users (id INT32, name VARCHAR, rating FLOAT32, UNIQUE INDEX users_key (id));"));
    check(create.table == "Users" && create.columns == std::vector<Column>{
        {"id", ColumnType::Int32}, {"name", ColumnType::Varchar}, {"rating", ColumnType::Float32}
    }, "CREATE should preserve names, declared types and column order");
    check(create.index && create.index->name == "users_key" && create.index->column == "id",
          "CREATE should parse an inline index");

    const auto insert = std::get<Insert>(parse("INSERT INTO Users VALUES (-2147483648, 'O''Brien; \\', +1.5e-1)"));
    check(insert.values == Tuple{std::numeric_limits<std::int32_t>::min(), std::string("O'Brien; \\"), 0.15f},
          "INSERT should parse signed numbers, escapes, semicolons and literal backslashes");
    const auto select = std::get<Select>(parse("SELECT rating,name FROM Users WHERE id <= 2147483647;"));
    check(select.columns == std::vector<std::string>{"rating", "name"} && select.where &&
          select.where->comparison == Comparison::LessEqual &&
          select.where->value == Value{std::numeric_limits<std::int32_t>::max()}, "SELECT should parse its predicate");
    const auto all = std::get<Select>(parse("SELECT *\nFROM Users"));
    check(all.columns.empty() && !all.where, "SELECT * should have no explicit projection");
    const auto update = std::get<Update>(parse("UPDATE Users SET name = '' WHERE id <> 5"));
    check(update.column == "name" && update.value == Value{std::string{}} &&
          update.where.comparison == Comparison::NotEqual, "UPDATE should parse assignment and predicate");
    const auto deletion = std::get<Delete>(parse("DELETE FROM Users WHERE rating > -0.5"));
    check(deletion.where.column == "rating" && deletion.where.comparison == Comparison::Greater,
          "DELETE should parse its predicate");
}

void testErrors() {
    for (const auto* input : {
             "", "CREATE TABLE t ()", "CREATE TABLE t (a INT)", "CREATE TABLE 9t (a INT32)",
             "CREATE TABLE t (a INT32, UNIQUE INDEX i (a), b INT32)", "CREATE INDEX i ON t (a)",
             "INSERT INTO t VALUES ()", "INSERT INTO t VALUES (2147483648)", "INSERT INTO t VALUES (1e99)",
             "INSERT INTO t VALUES (1e+)", "INSERT INTO t VALUES ('abc'')", "INSERT INTO t VALUES (NULL)",
             "SELECT FROM t", "SELECT *, id FROM t", "SELECT * FROM t JOIN u", "SELECT * FROM t; SELECT * FROM u",
             "SELECT * FROM t WHERE id ! 1", "SELECT * FROM t WHERE id = 1 AND id = 2", "SELECT * FROM t@",
             "UPDATE t SET id == 1 WHERE id = 2", "UPDATE t SET id = 1", "DELETE FROM t"
         }) {
        try {
            parse(input);
        } catch (const std::invalid_argument& error) {
            check(std::string_view(error.what()).starts_with("SQL byte "), "Syntax error should carry a position");
            continue;
        }
        throw std::runtime_error("Accepted invalid SQL: " + std::string(input));
    }
    const std::string tooLong = "SELECT * FROM " + std::string(256, 'a');
    try {
        parse(tooLong);
    } catch (const std::invalid_argument&) {
        return;
    }
    throw std::runtime_error("Accepted an overlong SQL identifier");
}

} // namespace

int main() {
    try {
        testStatements();
        testErrors();
        return EXIT_SUCCESS;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return EXIT_FAILURE;
    }
}
