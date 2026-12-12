#include "storage/b_plus_tree.hpp"
#include "common/serialization.hpp"
#include "storage/buffer_pool_manager.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <limits>
#include <stdexcept>
#include <unordered_set>
#include <utility>

namespace minidb {
namespace {

constexpr std::array<std::uint8_t, 4> METADATA_TAG{'M', 'D', 'B', 'T'};
constexpr std::array<std::uint8_t, 4> NODE_TAG{'M', 'B', 'T', 'N'};
constexpr std::uint16_t FORMAT_VERSION = 1;
constexpr std::size_t VERSION_OFFSET = 4;
constexpr std::size_t LEAF_CAPACITY_OFFSET = 6;
constexpr std::size_t INTERNAL_CAPACITY_OFFSET = 8;
constexpr std::size_t RESERVED_OFFSET = 10;
constexpr std::size_t ROOT_OFFSET = 12;
constexpr std::size_t NODE_OWNER_OFFSET = 4;
constexpr std::size_t FLAGS_OFFSET = 8;
constexpr std::size_t KEY_COUNT_OFFSET = 10;
constexpr std::size_t LINK_OFFSET = 12;
constexpr std::size_t HEADER_SIZE = 16;
constexpr std::size_t LEAF_ENTRY_SIZE = 10;
constexpr std::size_t INTERNAL_ENTRY_SIZE = 8;
constexpr std::uint16_t LEAF_FLAG = 1;
constexpr std::uint16_t NEXT_FLAG = 2;
constexpr BPlusTree::Capacities MAX_CAPACITIES{
    (PAGE_SIZE - HEADER_SIZE) / LEAF_ENTRY_SIZE,
    (PAGE_SIZE - HEADER_SIZE) / INTERNAL_ENTRY_SIZE
};

bool validCapacities(BPlusTree::Capacities capacities) {
    return capacities.leaf >= 2 && capacities.leaf <= MAX_CAPACITIES.leaf &&
           capacities.internal >= 2 && capacities.internal <= MAX_CAPACITIES.internal;
}

} // namespace

BPlusTree::BPlusTree(BufferPoolManager& pool, PageId metadataPageId)
    : pool_(pool), metadataPageId_(metadataPageId) {}

BPlusTree BPlusTree::create(BufferPoolManager& pool) {
    return create(pool, MAX_CAPACITIES);
}

BPlusTree BPlusTree::create(BufferPoolManager& pool, Capacities capacities) {
    if (!validCapacities(capacities)) {
        throw std::invalid_argument("B+ tree node capacity out of range");
    }
    const auto metadataPageId = pool.newPage().pageId();
    BPlusTree tree(pool, metadataPageId);
    const auto root = tree.allocateNode(Node{});
    tree.writeMetadata({capacities, root});
    return tree;
}

BPlusTree BPlusTree::open(BufferPoolManager& pool, PageId metadataPageId) {
    BPlusTree tree(pool, metadataPageId);
    const auto metadata = tree.readMetadata();
    tree.readNode(metadata, metadata.root);
    return tree;
}

PageId BPlusTree::metadataPageId() const {
    return metadataPageId_;
}

BPlusTree::LocatedNode BPlusTree::findLeaf(
    const Metadata& metadata, Key key, std::vector<PathStep>* path
) const {
    auto id = metadata.root;
    // Fanout is at least two, so a valid tree fits within 32 levels.
    for (int depth = 0; depth < std::numeric_limits<PageId>::digits; ++depth) {
        auto node = readNode(metadata, id);
        if (node.leaf) {
            return {id, std::move(node)};
        }
        const auto child = static_cast<std::size_t>(
            std::ranges::upper_bound(node.keys, key) - node.keys.begin());
        if (path) {
            path->push_back({id, child});
        }
        id = node.children[child];
    }
    throw std::runtime_error("Invalid B+ tree depth or child cycle");
}

std::optional<RID> BPlusTree::find(Key key) const {
    const auto leaf = findLeaf(readMetadata(), key);
    const auto entry = std::ranges::lower_bound(leaf.node.keys, key);
    if (entry == leaf.node.keys.end() || *entry != key) {
        return std::nullopt;
    }
    return leaf.node.records[entry - leaf.node.keys.begin()];
}

bool BPlusTree::insert(Key key, RID rid) {
    auto metadata = readMetadata();
    std::vector<PathStep> path;
    auto [leafId, leaf] = findLeaf(metadata, key, &path);
    const auto entry = std::ranges::lower_bound(leaf.keys, key);
    if (entry != leaf.keys.end() && *entry == key) {
        return false;
    }
    const auto offset = entry - leaf.keys.begin();
    leaf.keys.insert(entry, key);
    leaf.records.insert(leaf.records.begin() + offset, rid);
    if (leaf.keys.size() <= metadata.capacities.leaf) {
        writeNode(leafId, leaf);
        return true;
    }

    // Allocate new siblings before publishing changes to existing nodes.
    std::vector<LocatedNode> pending;
    pending.reserve(path.size() + 1);
    const auto middle = leaf.keys.size() / 2;
    Node rightLeaf;
    rightLeaf.next = leaf.next;
    rightLeaf.keys.assign(leaf.keys.begin() + middle, leaf.keys.end());
    rightLeaf.records.assign(leaf.records.begin() + middle, leaf.records.end());
    auto separator = rightLeaf.keys.front();
    auto sibling = allocateNode(rightLeaf);
    leaf.next = sibling;
    leaf.keys.resize(middle);
    leaf.records.resize(middle);
    pending.push_back({leafId, std::move(leaf)});

    bool needsNewRoot = true;
    for (auto step = path.rbegin(); step != path.rend(); ++step) {
        auto parent = readNode(metadata, step->id);
        parent.keys.insert(parent.keys.begin() + step->child, separator);
        parent.children.insert(parent.children.begin() + step->child + 1, sibling);
        if (parent.keys.size() <= metadata.capacities.internal) {
            pending.push_back({step->id, std::move(parent)});
            needsNewRoot = false;
            break;
        }

        const auto pivot = parent.keys.size() / 2;
        separator = parent.keys[pivot];
        Node right;
        right.leaf = false;
        right.keys.assign(parent.keys.begin() + pivot + 1, parent.keys.end());
        right.children.assign(parent.children.begin() + pivot + 1, parent.children.end());
        sibling = allocateNode(right);
        parent.keys.resize(pivot);
        parent.children.resize(pivot + 1);
        pending.push_back({step->id, std::move(parent)});
    }
    if (needsNewRoot) {
        Node root;
        root.leaf = false;
        root.keys = {separator};
        root.children = {metadata.root, sibling};
        metadata.root = allocateNode(root);
    }
    for (const auto& update : pending) {
        writeNode(update.id, update.node);
    }
    if (needsNewRoot) {
        writeMetadata(metadata);
    }
    return true;
}

bool BPlusTree::erase(Key key) {
    const auto metadata = readMetadata();
    std::vector<PathStep> path;
    auto [id, leaf] = findLeaf(metadata, key, &path);
    const auto entry = std::ranges::lower_bound(leaf.keys, key);
    if (entry == leaf.keys.end() || *entry != key) {
        return false;
    }
    const auto offset = entry - leaf.keys.begin();
    leaf.keys.erase(entry);
    leaf.records.erase(leaf.records.begin() + offset);

    std::optional<LocatedNode> repair;
    if (offset == 0 && !leaf.keys.empty()) {
        // Leftmost children have no separator of their own. The first turn
        // through a non-leftmost child marks where this lower bound is stored.
        const auto step = std::ranges::find_if(path.rbegin(), path.rend(),
                                               [](const PathStep& item) { return item.child != 0; });
        if (step != path.rend()) {
            auto parent = readNode(metadata, step->id);
            parent.keys[step->child - 1] = leaf.keys.front();
            repair.emplace(step->id, std::move(parent));
        }
    }
    writeNode(id, leaf);
    if (repair) {
        writeNode(repair->id, repair->node);
    }
    return true;
}

std::vector<BPlusTree::Entry> BPlusTree::range(Key lower, Key upper) const {
    std::vector<Entry> entries;
    if (lower > upper) {
        return entries;
    }
    const auto metadata = readMetadata();
    auto [id, leaf] = findLeaf(metadata, lower);
    std::unordered_set<PageId> visited;
    std::optional<Key> previous;
    for (;;) {
        if (!visited.insert(id).second || !leaf.leaf ||
            (previous && !leaf.keys.empty() && *previous >= leaf.keys.front())) {
            throw std::runtime_error("Invalid B+ tree leaf chain");
        }
        for (auto key = std::ranges::lower_bound(leaf.keys, lower); key != leaf.keys.end(); ++key) {
            if (*key > upper) {
                return entries;
            }
            entries.push_back({*key, leaf.records[key - leaf.keys.begin()]});
        }
        if (!leaf.next) {
            return entries;
        }
        if (!leaf.keys.empty()) {
            previous = leaf.keys.back();
        }
        id = *leaf.next;
        leaf = readNode(metadata, id);
    }
}

BPlusTree::Metadata BPlusTree::readMetadata() const {
    const auto page = pool_.fetchRead(metadataPageId_);
    const auto bytes = page.bytes();
    if (!std::ranges::equal(METADATA_TAG, bytes.first<4>()) ||
        deserializeUint16(bytes.data() + VERSION_OFFSET) != FORMAT_VERSION ||
        deserializeUint16(bytes.data() + RESERVED_OFFSET) != 0) {
        throw std::runtime_error("Invalid B+ tree metadata format");
    }
    const Metadata metadata{
        {deserializeUint16(bytes.data() + LEAF_CAPACITY_OFFSET),
         deserializeUint16(bytes.data() + INTERNAL_CAPACITY_OFFSET)},
        deserializeUint32(bytes.data() + ROOT_OFFSET)
    };
    if (!validCapacities(metadata.capacities) ||
        metadata.root <= metadataPageId_ || metadata.root >= pool_.getPageCount()) {
        throw std::runtime_error("Invalid B+ tree capacity or root");
    }
    return metadata;
}

void BPlusTree::writeMetadata(const Metadata& metadata) {
    auto page = pool_.fetchWrite(metadataPageId_);
    const auto bytes = page.mutableBytes();
    std::ranges::fill(bytes, std::uint8_t{0});
    std::ranges::copy(METADATA_TAG, bytes.begin());
    serializeUint16(FORMAT_VERSION, bytes.data() + VERSION_OFFSET);
    serializeUint16(metadata.capacities.leaf, bytes.data() + LEAF_CAPACITY_OFFSET);
    serializeUint16(metadata.capacities.internal, bytes.data() + INTERNAL_CAPACITY_OFFSET);
    serializeUint32(metadata.root, bytes.data() + ROOT_OFFSET);
}

BPlusTree::Node BPlusTree::readNode(const Metadata& metadata, PageId id) const {
    const auto page = pool_.fetchRead(id);
    const auto bytes = page.bytes();
    if (!std::ranges::equal(NODE_TAG, bytes.first<4>()) ||
        deserializeUint32(bytes.data() + NODE_OWNER_OFFSET) != metadataPageId_) {
        throw std::runtime_error("Invalid B+ tree node or owner");
    }

    const auto flags = deserializeUint16(bytes.data() + FLAGS_OFFSET);
    const auto count = deserializeUint16(bytes.data() + KEY_COUNT_OFFSET);
    const auto link = deserializeUint32(bytes.data() + LINK_OFFSET);
    Node node;
    node.leaf = (flags & LEAF_FLAG) != 0;
    const auto capacity = node.leaf ? metadata.capacities.leaf : metadata.capacities.internal;
    if ((flags & ~(LEAF_FLAG | NEXT_FLAG)) != 0 || count > capacity ||
        (!node.leaf && (flags != 0 || count == 0))) {
        throw std::runtime_error("Invalid B+ tree node header");
    }

    const auto pageCount = pool_.getPageCount();
    const auto checkedLink = [&](PageId target) {
        if (target <= metadataPageId_ || target == id || target >= pageCount) {
            throw std::runtime_error("Invalid B+ tree page link");
        }
        return target;
    };

    node.keys.reserve(count);
    if (node.leaf) {
        if (flags & NEXT_FLAG) {
            node.next = checkedLink(link);
        } else if (link != 0) {
            throw std::runtime_error("B+ tree leaf link is missing its presence flag");
        }
        node.records.reserve(count);
    } else {
        node.children.reserve(count + 1);
        node.children.push_back(checkedLink(link));
    }
    const auto entrySize = node.leaf ? LEAF_ENTRY_SIZE : INTERNAL_ENTRY_SIZE;
    for (std::size_t index = 0; index < count; ++index) {
        const auto* entry = bytes.data() + HEADER_SIZE + index * entrySize;
        const auto key = std::bit_cast<Key>(deserializeUint32(entry));
        if (!node.keys.empty() && key <= node.keys.back()) {
            throw std::runtime_error("B+ tree keys are out of order");
        }
        node.keys.push_back(key);
        const auto dataPage = deserializeUint32(entry + 4);
        if (node.leaf) {
            node.records.push_back({dataPage, deserializeUint16(entry + 8)});
        } else {
            node.children.push_back(checkedLink(dataPage));
        }
    }
    return node;
}

PageId BPlusTree::allocateNode(const Node& node) {
    auto page = pool_.newPage();
    encodeNode(page.mutableBytes(), node);
    return page.pageId();
}

void BPlusTree::writeNode(PageId id, const Node& node) {
    auto page = pool_.fetchWrite(id);
    encodeNode(page.mutableBytes(), node);
}

void BPlusTree::encodeNode(std::span<std::uint8_t, PAGE_SIZE> bytes, const Node& node) const {
    std::ranges::fill(bytes, std::uint8_t{0});
    std::ranges::copy(NODE_TAG, bytes.begin());
    serializeUint32(metadataPageId_, bytes.data() + NODE_OWNER_OFFSET);
    const auto flags = node.leaf ? LEAF_FLAG | (node.next ? NEXT_FLAG : 0) : 0;
    serializeUint16(static_cast<std::uint16_t>(flags), bytes.data() + FLAGS_OFFSET);
    serializeUint16(static_cast<std::uint16_t>(node.keys.size()), bytes.data() + KEY_COUNT_OFFSET);
    serializeUint32(node.leaf ? node.next.value_or(0) : node.children.front(),
                    bytes.data() + LINK_OFFSET);
    const auto entrySize = node.leaf ? LEAF_ENTRY_SIZE : INTERNAL_ENTRY_SIZE;
    for (std::size_t index = 0; index < node.keys.size(); ++index) {
        auto* entry = bytes.data() + HEADER_SIZE + index * entrySize;
        serializeUint32(std::bit_cast<std::uint32_t>(node.keys[index]), entry);
        if (node.leaf) {
            serializeUint32(node.records[index].pageId, entry + 4);
            serializeUint16(node.records[index].slotIndex, entry + 8);
        } else {
            serializeUint32(node.children[index + 1], entry + 4);
        }
    }
}

} // namespace minidb
