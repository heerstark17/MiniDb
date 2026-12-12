#include "sql/executor.hpp"

#include <algorithm>
#include <limits>
#include <stdexcept>
#include <utility>

namespace minidb::sql {
namespace {

struct BoundPredicate {
    std::size_t column;
    Comparison comparison;
    const Value& value;

    bool matches(const Tuple& row) const {
        // The schema guarantees both variants hold the same type.
        const auto& field = row[column];
        switch (comparison) {
        case Comparison::Equal: return field == value;
        case Comparison::NotEqual: return field != value;
        case Comparison::Less: return field < value;
        case Comparison::LessEqual: return field <= value;
        case Comparison::Greater: return field > value;
        case Comparison::GreaterEqual: return field >= value;
        }
        throw std::logic_error("Unknown comparison");
    }
};

std::size_t bindValue(const Schema& schema, std::string_view name, const Value& value) {
    const auto column = schema.columnIndex(name);
    const auto type = schema.layout()[column];
    if ((type == ColumnType::Int32 && std::holds_alternative<std::int32_t>(value)) ||
        (type == ColumnType::Varchar && std::holds_alternative<std::string>(value)) ||
        (type == ColumnType::Float32 && std::holds_alternative<float>(value))) {
        return column;
    }
    throw std::invalid_argument("Literal type does not match column " + std::string(name));
}

BoundPredicate bindPredicate(const Schema& schema, const Predicate& predicate) {
    return {bindValue(schema, predicate.column, predicate.value), predicate.comparison, predicate.value};
}

std::vector<CatalogTable::Row> selectRows(const CatalogTable& table,
                                         const std::optional<BoundPredicate>& predicate, SelectAccess access) {
    const auto& index = table.definition().index;
    if (access == SelectAccess::TableScan || !predicate || !index || index->column != predicate->column ||
        predicate->comparison == Comparison::NotEqual) {
        return table.scan();
    }

    const auto key = std::get<std::int32_t>(predicate->value);
    if (predicate->comparison == Comparison::Equal) {
        if (const auto rid = table.findByKey(key)) return {{*rid, table.fetch(*rid)}};
        return {};
    }

    auto lower = std::numeric_limits<std::int32_t>::min();
    auto upper = std::numeric_limits<std::int32_t>::max();
    switch (predicate->comparison) {
    case Comparison::Less:
        if (key == lower) return {};
        upper = key - 1;
        break;
    case Comparison::LessEqual: upper = key; break;
    case Comparison::Greater:
        if (key == upper) return {};
        lower = key + 1;
        break;
    case Comparison::GreaterEqual: lower = key; break;
    default: throw std::logic_error("Expected range comparison");
    }

    auto entries = table.rangeByKey(lower, upper);
    // Match the heap scan's page-and-slot order before fetching the tuples.
    std::ranges::sort(entries, [](const auto& first, const auto& second) {
        return std::pair(first.rid.pageId, first.rid.slotIndex) < std::pair(second.rid.pageId, second.rid.slotIndex);
    });
    std::vector<CatalogTable::Row> rows;
    rows.reserve(entries.size());
    for (const auto& entry : entries) rows.push_back({entry.rid, table.fetch(entry.rid)});
    return rows;
}

class Executor {
public:
    Executor(Catalog& catalog, SelectAccess access) : catalog_(catalog), access_(access) {}

    Result operator()(TransactionCommand) const {
        throw std::logic_error("Transaction commands require a SQL session");
    }

    Result operator()(const CreateTable& statement) const {
        catalog_.createTable(statement.table, Schema(statement.columns), statement.index);
        return std::size_t{0};
    }

    Result operator()(const Insert& statement) const {
        auto table = catalog_.openTable(statement.table);
        table.insert(statement.values);
        return std::size_t{1};
    }

    Result operator()(const Select& statement) const {
        const auto table = catalog_.openTable(statement.table);
        const auto& schema = table.definition().schema;
        QueryResult result;
        std::vector<std::size_t> projection;
        if (statement.columns.empty()) {
            for (const auto& column : schema.columns()) result.columns.push_back(column.name);
        } else {
            result.columns = statement.columns;
            for (const auto& name : statement.columns) projection.push_back(schema.columnIndex(name));
        }

        std::optional<BoundPredicate> predicate;
        if (statement.where) predicate.emplace(bindPredicate(schema, *statement.where));
        for (auto& row : selectRows(table, predicate, access_)) {
            if (predicate && !predicate->matches(row.values)) continue;
            if (projection.empty()) {
                result.rows.push_back(std::move(row.values));
            } else {
                Tuple projected;
                projected.reserve(projection.size());
                for (const auto column : projection) projected.push_back(row.values[column]);
                result.rows.push_back(std::move(projected));
            }
        }
        return result;
    }

    Result operator()(const Update& statement) const {
        auto table = catalog_.openTable(statement.table);
        const auto& definition = table.definition();
        const auto column = bindValue(definition.schema, statement.column, statement.value);
        const auto predicate = bindPredicate(definition.schema, statement.where);
        auto rows = table.scan();
        std::erase_if(rows, [&](const auto& row) { return !predicate.matches(row.values); });
        if (definition.index && definition.index->column == column && rows.size() > 1) {
            throw std::invalid_argument("UPDATE would assign the same unique key to multiple rows");
        }
        for (auto& row : rows) {
            row.values[column] = statement.value;
            if (!table.update(row.rid, row.values)) {
                throw std::length_error("Updated row cannot fit on its current page");
            }
        }
        return rows.size();
    }

    Result operator()(const Delete& statement) const {
        auto table = catalog_.openTable(statement.table);
        const auto predicate = bindPredicate(table.definition().schema, statement.where);
        std::size_t removed = 0;
        for (const auto& row : table.scan()) {
            if (predicate.matches(row.values)) {
                table.erase(row.rid);
                ++removed;
            }
        }
        return removed;
    }

private:
    Catalog& catalog_;
    SelectAccess access_;
};

} // namespace

Result execute(Catalog& catalog, const Statement& statement, SelectAccess access) {
    return std::visit(Executor(catalog, access), statement);
}

} // namespace minidb::sql
