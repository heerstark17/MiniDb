#pragma once

#include "storage/rid.hpp"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

namespace minidb {

class BufferPoolManager;

// A single-writer unique INT32 index. Save the metadata page ID for reopening.
// The pool must outlive the index. Flush the pool and sync the disk for
// durability. Callers maintain heap and index entries as separate operations.
class BPlusTree {
public:
    using Key = std::int32_t;

    struct Capacities {
        std::uint16_t leaf;
        std::uint16_t internal;
    };

    struct Entry {
        Key key;
        RID rid;
        bool operator==(const Entry&) const = default;
    };

    static BPlusTree create(BufferPoolManager& pool);
    static BPlusTree create(BufferPoolManager& pool, Capacities capacities);
    static BPlusTree open(BufferPoolManager& pool, PageId metadataPageId);

    PageId metadataPageId() const;
    std::optional<RID> find(Key key) const;
    bool insert(Key key, RID rid); // Returns false if the key already exists.
    bool erase(Key key); // Keeps empty nodes in their original key ranges.
    std::vector<Entry> range(Key lower, Key upper) const; // Both bounds are inclusive.

private:
    struct Metadata {
        Capacities capacities;
        PageId root;
    };

    struct Node {
        bool leaf = true;
        std::optional<PageId> next;
        std::vector<Key> keys;
        std::vector<RID> records;
        std::vector<PageId> children;
    };

    struct LocatedNode {
        PageId id;
        Node node;
    };

    struct PathStep {
        PageId id;
        std::size_t child;
    };

    BPlusTree(BufferPoolManager& pool, PageId metadataPageId);
    Metadata readMetadata() const;
    void writeMetadata(const Metadata& metadata);
    Node readNode(const Metadata& metadata, PageId id) const;
    PageId allocateNode(const Node& node);
    void writeNode(PageId id, const Node& node);
    void encodeNode(std::span<std::uint8_t, PAGE_SIZE> bytes, const Node& node) const;
    LocatedNode findLeaf(const Metadata& metadata, Key key,
                         std::vector<PathStep>* path = nullptr) const;

    BufferPoolManager& pool_;
    PageId metadataPageId_;
};

} // namespace minidb
