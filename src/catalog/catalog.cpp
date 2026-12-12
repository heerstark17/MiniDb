#include "catalog/catalog.hpp"
#include "common/serialization.hpp"
#include "storage/buffer_pool_manager.hpp"
#include "storage/slotted_page.hpp"

#include <algorithm>
#include <array>
#include <stdexcept>
#include <unordered_set>
#include <utility>

namespace minidb {
namespace {

constexpr std::array<std::uint8_t, 4> CATALOG_TAG{'M', 'D', 'B', 'C'};
constexpr std::uint16_t CATALOG_VERSION = 1;
constexpr std::size_t VERSION_OFFSET = 4;
constexpr std::size_t RESERVED_OFFSET = 6;
constexpr std::size_t DEFINITIONS_ROOT_OFFSET = 8;
constexpr std::size_t INDEX_ROOT_OFFSET = 4;
constexpr std::size_t INDEX_COLUMN_OFFSET = 8;
constexpr std::size_t TABLE_FLAGS_OFFSET = 10;
constexpr std::size_t COLUMN_COUNT_OFFSET = 12;
constexpr std::size_t TABLE_HEADER_SIZE = 14;
constexpr std::uint16_t HAS_INDEX = 1;

std::uint8_t typeTag(ColumnType type) {
    switch (type) {
    case ColumnType::Int32: return 1;
    case ColumnType::Varchar: return 2;
    case ColumnType::Float32: return 3;
    }
    throw std::invalid_argument("Unknown catalog column type");
}

ColumnType columnType(std::uint8_t tag) {
    switch (tag) {
    case 1: return ColumnType::Int32;
    case 2: return ColumnType::Varchar;
    case 3: return ColumnType::Float32;
    }
    throw std::runtime_error("Unknown catalog column type tag");
}

void appendName(std::vector<std::uint8_t>& bytes, std::string_view name) {
    bytes.push_back(static_cast<std::uint8_t>(name.size()));
    bytes.insert(bytes.end(), name.begin(), name.end());
}

std::vector<std::uint8_t> encodeDefinition(const TableDefinition& definition) {
    std::vector<std::uint8_t> bytes(TABLE_HEADER_SIZE);
    serializeUint32(definition.heapRoot, bytes.data());
    serializeUint16(static_cast<std::uint16_t>(definition.schema.columns().size()),
                    bytes.data() + COLUMN_COUNT_OFFSET);
    appendName(bytes, definition.name);
    for (const auto& column : definition.schema.columns()) {
        bytes.push_back(typeTag(column.type));
        appendName(bytes, column.name);
    }
    if (definition.index) {
        serializeUint32(definition.index->metadataPage, bytes.data() + INDEX_ROOT_OFFSET);
        serializeUint16(definition.index->column, bytes.data() + INDEX_COLUMN_OFFSET);
        serializeUint16(HAS_INDEX, bytes.data() + TABLE_FLAGS_OFFSET);
        appendName(bytes, definition.index->name);
    }
    return bytes;
}

class DefinitionReader {
public:
    explicit DefinitionReader(std::span<const std::uint8_t> bytes) : bytes_(bytes) {}

    std::span<const std::uint8_t> take(std::size_t size) {
        if (size > bytes_.size()) {
            throw std::runtime_error("Truncated catalog table definition");
        }
        const auto result = bytes_.first(size);
        bytes_ = bytes_.subspan(size);
        return result;
    }

    std::string name() {
        const auto size = take(1).front();
        const auto bytes = take(size);
        std::string result(bytes.begin(), bytes.end());
        if (!isValidIdentifier(result)) {
            throw std::runtime_error("Invalid catalog identifier");
        }
        return result;
    }

    std::size_t remaining() const { return bytes_.size(); }

private:
    std::span<const std::uint8_t> bytes_;
};

TableDefinition decodeDefinition(std::span<const std::uint8_t> bytes) {
    DefinitionReader reader(bytes);
    const auto header = reader.take(TABLE_HEADER_SIZE);
    const auto root = deserializeUint32(header.data());
    const auto indexRoot = deserializeUint32(header.data() + INDEX_ROOT_OFFSET);
    const auto indexColumn = deserializeUint16(header.data() + INDEX_COLUMN_OFFSET);
    const auto flags = deserializeUint16(header.data() + TABLE_FLAGS_OFFSET);
    const auto count = deserializeUint16(header.data() + COLUMN_COUNT_OFFSET);
    if (flags > HAS_INDEX || (flags == 0 && (indexRoot != 0 || indexColumn != 0))) {
        throw std::runtime_error("Invalid catalog table flags");
    }
    auto name = reader.name();
    if (count == 0 || count > reader.remaining() / 3) {
        throw std::runtime_error("Invalid catalog column count");
    }
    std::vector<Column> columns;
    columns.reserve(count);
    for (std::size_t index = 0; index < count; ++index) {
        const auto type = columnType(reader.take(1).front());
        columns.push_back({reader.name(), type});
    }
    std::optional<IndexDefinition> index;
    if (flags == HAS_INDEX) {
        if (indexColumn >= columns.size() || columns[indexColumn].type != ColumnType::Int32) {
            throw std::runtime_error("Invalid catalog indexed column");
        }
        index.emplace(reader.name(), indexColumn, indexRoot);
    }
    if (reader.remaining() != 0) {
        throw std::runtime_error("Trailing bytes in catalog definition");
    }
    try {
        return {std::move(name), Schema(std::move(columns)), root, std::move(index)};
    } catch (const std::invalid_argument&) {
        throw std::runtime_error("Invalid persisted schema");
    }
}

} // namespace

Catalog::Catalog(BufferPoolManager& pool, PageId rootPageId, TableHeap definitions)
    : pool_(pool), rootPageId_(rootPageId), definitions_(definitions) {}

Catalog Catalog::create(BufferPoolManager& pool) {
    const auto id = pool.newPage().pageId();
    auto definitions = TableHeap::create(pool);
    auto root = pool.fetchWrite(id);
    const auto bytes = root.mutableBytes();
    std::ranges::copy(CATALOG_TAG, bytes.begin());
    serializeUint16(CATALOG_VERSION, bytes.data() + VERSION_OFFSET);
    serializeUint32(definitions.rootPageId(), bytes.data() + DEFINITIONS_ROOT_OFFSET);
    return Catalog(pool, id, definitions);
}

Catalog Catalog::open(BufferPoolManager& pool, PageId rootPageId) {
    PageId definitionsRoot;
    {
        const auto root = pool.fetchRead(rootPageId);
        const auto bytes = root.bytes();
        if (!std::ranges::equal(CATALOG_TAG, bytes.first<4>()) ||
            deserializeUint16(bytes.data() + VERSION_OFFSET) != CATALOG_VERSION ||
            deserializeUint16(bytes.data() + RESERVED_OFFSET) != 0) {
            throw std::runtime_error("Invalid catalog root format");
        }
        definitionsRoot = deserializeUint32(bytes.data() + DEFINITIONS_ROOT_OFFSET);
        if (definitionsRoot <= rootPageId || definitionsRoot >= pool.getPageCount()) {
            throw std::runtime_error("Invalid catalog definitions root");
        }
    }
    return Catalog(pool, rootPageId, TableHeap::open(pool, definitionsRoot));
}

PageId Catalog::rootPageId() const {
    return rootPageId_;
}

CatalogTable Catalog::createTable(std::string name, Schema schema, std::optional<IndexSpec> index) {
    if (!isValidIdentifier(name)) {
        throw std::invalid_argument("Invalid table name");
    }
    const auto tables = listTables();
    if (std::ranges::find(tables, name, &TableDefinition::name) != tables.end()) {
        throw std::invalid_argument("Table name already exists");
    }
    TableDefinition definition{std::move(name), std::move(schema), 0, std::nullopt};
    if (index) {
        if (!isValidIdentifier(index->name) || std::ranges::any_of(tables, [&](const auto& table) {
                return table.index && table.index->name == index->name;
            })) {
            throw std::invalid_argument("Invalid or duplicate index name");
        }
        const auto column = definition.schema.columnIndex(index->column);
        if (definition.schema.columns()[column].type != ColumnType::Int32) {
            throw std::invalid_argument("Index requires an INT32 column");
        }
        definition.index.emplace(std::move(index->name), static_cast<std::uint16_t>(column), 0);
    }
    auto bytes = encodeDefinition(definition);
    if (bytes.size() > SlottedPage::maxRecordSize()) {
        throw std::length_error("Table definition exceeds the maximum catalog record size");
    }
    auto heap = TableHeap::create(pool_);
    definition.heapRoot = heap.rootPageId();
    serializeUint32(definition.heapRoot, bytes.data());
    std::optional<BPlusTree> tree;
    if (definition.index) {
        tree.emplace(BPlusTree::create(pool_));
        definition.index->metadataPage = tree->metadataPageId();
        serializeUint32(definition.index->metadataPage, bytes.data() + INDEX_ROOT_OFFSET);
    }
    definitions_.insert(bytes);
    return CatalogTable(std::move(definition), heap, std::move(tree));
}

CatalogTable Catalog::openTable(std::string_view name) const {
    auto tables = listTables();
    const auto table = std::ranges::find(tables, name, &TableDefinition::name);
    if (table == tables.end()) {
        throw std::out_of_range("Table does not exist");
    }
    auto heap = TableHeap::open(pool_, table->heapRoot);
    std::optional<BPlusTree> tree;
    if (table->index) {
        tree.emplace(BPlusTree::open(pool_, table->index->metadataPage));
    }
    return CatalogTable(std::move(*table), heap, std::move(tree));
}

std::vector<TableDefinition> Catalog::listTables() const {
    const auto rows = definitions_.scan();
    const auto pageCount = pool_.getPageCount();
    std::vector<TableDefinition> tables;
    tables.reserve(rows.size());
    std::unordered_set<std::string> names;
    std::unordered_set<std::string> indexNames;
    std::unordered_set<PageId> roots;
    for (const auto& row : rows) {
        auto table = decodeDefinition(row.bytes);
        if (table.heapRoot <= definitions_.rootPageId() || table.heapRoot >= pageCount ||
            !roots.insert(table.heapRoot).second || !names.insert(table.name).second) {
            throw std::runtime_error("Invalid or duplicate catalog table reference");
        }
        if (table.index &&
            (table.index->metadataPage <= table.heapRoot || table.index->metadataPage >= pageCount ||
             !roots.insert(table.index->metadataPage).second || !indexNames.insert(table.index->name).second)) {
            throw std::runtime_error("Invalid or duplicate catalog index reference");
        }
        tables.push_back(std::move(table));
    }
    return tables;
}

} // namespace minidb
