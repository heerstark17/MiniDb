#pragma once

#include "sql/parser.hpp"

namespace minidb::sql {

struct QueryResult {
    std::vector<std::string> columns;
    std::vector<Tuple> rows;
};

// SELECT returns rows. Writes return the number of affected rows.
using Result = std::variant<QueryResult, std::size_t>;

enum class SelectAccess { Automatic, TableScan };

Result execute(Catalog& catalog, const Statement& statement,
               SelectAccess access = SelectAccess::Automatic);

} // namespace minidb::sql
