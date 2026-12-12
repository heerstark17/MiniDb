#pragma once

#include "catalog/schema.hpp"
#include "storage/b_plus_tree.hpp"
#include "storage/table_heap.hpp"

namespace minidb {

struct IndexSpec {
    std::string name;
    std::string column;
};

struct IndexDefinition {
    std::string name;
    std::uint16_t column;
    PageId metadataPage;
};

struct TableDefinition {
    std::string name;
    Schema schema;
    PageId heapRoot;
    std::optional<IndexDefinition> index;
};

// A named table whose bytes are decoded using its catalog schema. Mutations
// assume a single writer. Indexed mutations compensate for recoverable
// failures. A failed compensation is reported as an error. Heap and index
// changes can persist independently on a crash or an unrecoverable I/O error.
class CatalogTable {
public:
    struct Row {
        RID rid;
        Tuple values;
    };

    const TableDefinition& definition() const;
    RID insert(const Tuple& tuple);
    Tuple fetch(RID rid) const;
    std::vector<Row> scan() const;
    void erase(RID rid);
    bool update(RID rid, const Tuple& tuple); // False if the row cannot fit on its current page.

    // Indexed lookups require a configured index.
    std::optional<RID> findByKey(BPlusTree::Key key) const;
    std::vector<BPlusTree::Entry> rangeByKey(BPlusTree::Key lower, BPlusTree::Key upper) const;

private:
    friend class Catalog;
    CatalogTable(TableDefinition definition, TableHeap heap, std::optional<BPlusTree> index);
    BPlusTree::Key indexedKey(const Tuple& tuple) const;
    const BPlusTree& requireIndex() const;
    void restoreIndexEntry(BPlusTree::Key key, RID rid);

    TableDefinition definition_;
    TableHeap heap_;
    std::optional<BPlusTree> index_;
};

// The pool must outlive the catalog and its tables. Save the root ID to
// reopen the catalog. Flush the pool and sync the disk for durability.
class Catalog {
public:
    static Catalog create(BufferPoolManager& pool);
    static Catalog open(BufferPoolManager& pool, PageId rootPageId);

    PageId rootPageId() const;
    CatalogTable createTable(std::string name, Schema schema, std::optional<IndexSpec> index = std::nullopt);
    CatalogTable openTable(std::string_view name) const;
    std::vector<TableDefinition> listTables() const;

private:
    Catalog(BufferPoolManager& pool, PageId rootPageId, TableHeap definitions);

    BufferPoolManager& pool_;
    PageId rootPageId_;
    TableHeap definitions_;
};

} // namespace minidb
