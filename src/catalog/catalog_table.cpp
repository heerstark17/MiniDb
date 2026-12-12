#include "catalog/catalog.hpp"

#include <exception>
#include <stdexcept>
#include <utility>

namespace minidb {
namespace {

void requireChange(bool changed) {
    if (!changed) {
        throw std::runtime_error("Catalog heap and index disagree");
    }
}

template <typename Apply, typename Undo>
void applyOrUndo(Apply apply, Undo undo) {
    try {
        apply();
    } catch (...) {
        try {
            undo();
        } catch (...) {
            std::throw_with_nested(std::runtime_error("Catalog mutation rollback failed"));
        }
        throw;
    }
}

} // namespace

CatalogTable::CatalogTable(TableDefinition definition, TableHeap heap, std::optional<BPlusTree> index)
    : definition_(std::move(definition)), heap_(heap), index_(std::move(index)) {}

const TableDefinition& CatalogTable::definition() const {
    return definition_;
}

RID CatalogTable::insert(const Tuple& tuple) {
    const auto bytes = serializeTuple(tuple, definition_.schema.layout());
    if (!index_) {
        return heap_.insert(bytes);
    }
    const auto key = indexedKey(tuple);
    if (index_->find(key)) {
        throw std::invalid_argument("Duplicate indexed key");
    }
    const auto rid = heap_.insert(bytes);
    applyOrUndo([&] {
        requireChange(index_->insert(key, rid));
    }, [&] {
        if (index_->find(key) == rid) {
            requireChange(index_->erase(key));
        }
        requireChange(heap_.erase(rid));
    });
    return rid;
}

Tuple CatalogTable::fetch(RID rid) const {
    return deserializeTuple(heap_.fetch(rid), definition_.schema.layout());
}

std::vector<CatalogTable::Row> CatalogTable::scan() const {
    const auto records = heap_.scan();
    std::vector<Row> rows;
    rows.reserve(records.size());
    for (const auto& record : records) {
        rows.push_back({record.rid, deserializeTuple(record.bytes, definition_.schema.layout())});
    }
    return rows;
}

void CatalogTable::erase(RID rid) {
    if (!index_) {
        if (!heap_.erase(rid)) {
            throw std::out_of_range("Record has already been deleted");
        }
        return;
    }
    const auto key = indexedKey(fetch(rid));
    requireChange(index_->find(key) == rid);
    // Keep the row until index deletion succeeds. A tombstoned RID cannot be restored.
    applyOrUndo([&] {
        requireChange(index_->erase(key));
        requireChange(heap_.erase(rid));
    }, [&] {
        restoreIndexEntry(key, rid);
    });
}

bool CatalogTable::update(RID rid, const Tuple& tuple) {
    const auto& layout = definition_.schema.layout();
    const auto bytes = serializeTuple(tuple, layout);
    if (!index_) {
        return heap_.update(rid, bytes);
    }
    const auto oldBytes = heap_.fetch(rid);
    const auto oldKey = indexedKey(deserializeTuple(oldBytes, layout));
    const auto newKey = indexedKey(tuple);
    requireChange(index_->find(oldKey) == rid);
    if (oldKey == newKey) {
        return heap_.update(rid, bytes);
    }
    if (index_->find(newKey)) {
        throw std::invalid_argument("Duplicate indexed key");
    }
    if (!heap_.update(rid, bytes)) {
        return false;
    }
    applyOrUndo([&] {
        requireChange(index_->insert(newKey, rid));
        requireChange(index_->erase(oldKey));
    }, [&] {
        requireChange(heap_.update(rid, oldBytes));
        if (index_->find(newKey) == rid) {
            requireChange(index_->erase(newKey));
        }
        restoreIndexEntry(oldKey, rid);
    });
    return true;
}

BPlusTree::Key CatalogTable::indexedKey(const Tuple& tuple) const {
    return std::get<BPlusTree::Key>(tuple[definition_.index->column]);
}

const BPlusTree& CatalogTable::requireIndex() const {
    if (!index_) {
        throw std::logic_error("Table has no index");
    }
    return *index_;
}

void CatalogTable::restoreIndexEntry(BPlusTree::Key key, RID rid) {
    const auto existing = index_->find(key);
    requireChange(existing ? *existing == rid : index_->insert(key, rid));
}

std::optional<RID> CatalogTable::findByKey(BPlusTree::Key key) const {
    return requireIndex().find(key);
}

std::vector<BPlusTree::Entry> CatalogTable::rangeByKey(BPlusTree::Key lower, BPlusTree::Key upper) const {
    return requireIndex().range(lower, upper);
}

} // namespace minidb
