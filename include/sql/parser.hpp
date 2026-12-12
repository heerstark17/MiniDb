#pragma once

#include "catalog/catalog.hpp"

#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace minidb::sql {

enum class Comparison { Equal, NotEqual, Less, LessEqual, Greater, GreaterEqual };

struct Predicate {
    std::string column;
    Comparison comparison;
    Value value;
};

struct CreateTable {
    std::string table;
    std::vector<Column> columns;
    std::optional<IndexSpec> index;
};

struct Insert {
    std::string table;
    Tuple values;
};

struct Select {
    std::string table;
    std::vector<std::string> columns; // Empty represents *.
    std::optional<Predicate> where;
};

struct Update {
    std::string table;
    std::string column;
    Value value;
    Predicate where;
};

struct Delete {
    std::string table;
    Predicate where;
};

enum class TransactionCommand { Begin, Commit, Rollback };

using Statement = std::variant<CreateTable, Insert, Select, Update, Delete, TransactionCommand>;

// Parses exactly one statement with an optional terminal semicolon.
Statement parse(std::string_view input);

} // namespace minidb::sql
