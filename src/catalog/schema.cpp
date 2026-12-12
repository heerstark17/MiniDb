#include "catalog/schema.hpp"

#include <algorithm>
#include <limits>
#include <stdexcept>
#include <unordered_set>
#include <utility>

namespace minidb {

bool isValidIdentifier(std::string_view name) {
    const auto startsName = [](char ch) {
        return (ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') || ch == '_';
    };
    return !name.empty() && name.size() <= 255 && startsName(name.front()) &&
           std::ranges::all_of(name.substr(1), [&](char ch) {
               return startsName(ch) || (ch >= '0' && ch <= '9');
           });
}

Schema::Schema(std::vector<Column> columns) : columns_(std::move(columns)) {
    if (columns_.empty() || columns_.size() > std::numeric_limits<std::uint16_t>::max()) {
        throw std::invalid_argument("Schema column count out of range");
    }
    layout_.reserve(columns_.size());
    std::unordered_set<std::string_view> names;
    for (const auto& column : columns_) {
        if (!isValidIdentifier(column.name) || !names.insert(column.name).second) {
            throw std::invalid_argument("Invalid or duplicate column name");
        }
        switch (column.type) {
        case ColumnType::Int32:
        case ColumnType::Varchar:
        case ColumnType::Float32:
            layout_.push_back(column.type);
            break;
        default:
            throw std::invalid_argument("Unknown schema column type");
        }
    }
}

const std::vector<Column>& Schema::columns() const {
    return columns_;
}

const TupleLayout& Schema::layout() const {
    return layout_;
}

std::size_t Schema::columnIndex(std::string_view name) const {
    const auto column = std::ranges::find(columns_, name, &Column::name);
    if (column == columns_.end()) {
        throw std::out_of_range("Column does not exist");
    }
    return static_cast<std::size_t>(column - columns_.begin());
}

} // namespace minidb
