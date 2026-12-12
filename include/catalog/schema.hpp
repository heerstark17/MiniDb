#pragma once

#include "storage/tuple.hpp"

#include <cstddef>
#include <string_view>

namespace minidb {

// Identifiers are case-sensitive ASCII names with at most 255 bytes.
bool isValidIdentifier(std::string_view name);

struct Column {
    std::string name;
    ColumnType type;

    bool operator==(const Column&) const = default;
};

class Schema {
public:
    explicit Schema(std::vector<Column> columns);

    const std::vector<Column>& columns() const;
    const TupleLayout& layout() const;
    std::size_t columnIndex(std::string_view name) const;

private:
    std::vector<Column> columns_;
    TupleLayout layout_;
};

} // namespace minidb
