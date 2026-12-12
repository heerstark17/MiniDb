#include "storage/b_plus_tree.hpp"
#include "common/serialization.hpp"
#include "storage/buffer_pool_manager.hpp"
#include "storage/table_heap.hpp"
#include "storage/tuple.hpp"

#include <algorithm>
#include <array>
#include <cstdlib>
#include <iostream>
#include <limits>
#include <map>
#include <random>
#include <string>
#include <stdexcept>
#include <unistd.h>

namespace {

using namespace minidb;

void check(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

template <typename Exception, typename Function>
void expectThrows(Function action, const char* message) {
    try {
        action();
    } catch (const Exception&) {
        return;
    }
    throw std::runtime_error(message);
}

class TempFile {
public:
    TempFile() {
        const int fd = ::mkstemp(path_);
        if (fd < 0) throw std::runtime_error("Could not create index test file");
        ::close(fd);
    }
    ~TempFile() { ::unlink(path_); }
    const char* path() const { return path_; }

private:
    char path_[32] = "/tmp/minidb-index-XXXXXX";
};

void testCreateAndOpen() {
    TempFile file;
    PageId metadata{};
    {
        DiskManager disk(file.path());
        BufferPoolManager pool(disk, 1);
        expectThrows<std::invalid_argument>([&] { BPlusTree::create(pool, {1, 2}); }, "Tiny leaf capacity");
        expectThrows<std::invalid_argument>([&] { BPlusTree::create(pool, {2, 511}); }, "Oversized internal capacity");
        check(disk.getPageCount() == 0, "Invalid capacities allocated disk pages");
        const auto tree = BPlusTree::create(pool, {3, 4});
        metadata = tree.metadataPageId();
        check(metadata == 0 && disk.getPageCount() == 2, "Create allocates metadata and empty leaf");
        const std::array<std::uint8_t, 16> expectedMetadata{
            'M', 'D', 'B', 'T', 1, 0, 3, 0, 4, 0, 0, 0, 1, 0, 0, 0
        };
        check(std::ranges::equal(pool.fetchRead(metadata).bytes().first<16>(), expectedMetadata),
              "Metadata has the expected version, capacities and root bytes");
        const std::array<std::uint8_t, 16> expectedLeaf{
            'M', 'B', 'T', 'N', 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0
        };
        check(std::ranges::equal(pool.fetchRead(1).bytes().first<16>(), expectedLeaf),
              "Empty root leaf has owner and no next leaf");
        pool.flushAll();
        disk.sync();
    }
    {
        DiskManager disk(file.path());
        BufferPoolManager pool(disk, 1);
        check(BPlusTree::open(pool, metadata).metadataPageId() == metadata, "Open persisted index");
        expectThrows<std::runtime_error>([&] { BPlusTree::open(pool, 1); }, "Opened a leaf as metadata");
        {
            auto page = pool.fetchWrite(0);
            serializeUint16(2, page.mutableBytes().data() + 4);
        }
        expectThrows<std::runtime_error>([&] { BPlusTree::open(pool, metadata); }, "Opened unsupported version");
    }
}

void testSplitsAndRange() {
    TempFile file;
    DiskManager disk(file.path());
    BufferPoolManager pool(disk, 1);
    auto tree = BPlusTree::create(pool, {2, 2});
    check(!tree.find(0) && tree.range(-10, 10).empty(), "Empty tree lookups");
    const auto metadata = tree.metadataPageId();
    const auto otherHandle = BPlusTree::open(pool, metadata);
    for (int key = 20; key >= -20; --key) {
        check(tree.insert(key, {static_cast<PageId>(key + 20), 7}), "Insert descending keys");
    }
    constexpr auto min = std::numeric_limits<BPlusTree::Key>::min();
    constexpr auto max = std::numeric_limits<BPlusTree::Key>::max();
    constexpr RID edge{std::numeric_limits<PageId>::max(), 65535};
    check(tree.insert(min, edge) && tree.insert(max, edge), "Store the full signed key and RID ranges");
    check(otherHandle.find(min) == edge && otherHandle.find(max) == edge,
          "Existing handle follows the current root after splitting");
    const auto root = deserializeUint32(pool.fetchRead(metadata).bytes().data() + 12);
    check(root > 1, "Splits must replace the original root");
    const auto firstChild = deserializeUint32(pool.fetchRead(root).bytes().data() + 12);
    check(deserializeUint16(pool.fetchRead(firstChild).bytes().data() + 8) == 0,
          "An internal child verifies multi-level splits");

    for (int key = -20; key <= 20; ++key) {
        check(tree.find(key) == RID{static_cast<PageId>(key + 20), 7}, "Point lookup through separators");
    }
    const auto pages = disk.getPageCount();
    check(!tree.insert(0, {3, 3}) && disk.getPageCount() == pages, "Reject duplicate without splitting");
    check(tree.find(0) == RID{20, 7} && !tree.find(21), "Duplicate preserves the original RID");
    const auto rows = tree.range(-8, 8);
    check(rows.size() == 17, "Inclusive range crosses leaf boundaries");
    for (std::size_t index = 0; index < rows.size(); ++index) {
        check(rows[index] == BPlusTree::Entry{static_cast<int>(index) - 8,
                                             {static_cast<PageId>(index + 12), 7}}, "Range order and RIDs");
    }
    check(tree.range(max, max) == std::vector<BPlusTree::Entry>{{max, edge}}, "Maximum-key endpoint");
    check(tree.range(30, 20).empty(), "Inverted range");
}

void testDeletionAndSparseRouting() {
    TempFile file;
    DiskManager disk(file.path());
    BufferPoolManager pool(disk, 1);
    auto tree = BPlusTree::create(pool, {3, 3});
    for (int key = 1; key <= 4; ++key) {
        check(tree.insert(key, {static_cast<PageId>(key), 0}), "Prepare two leaves");
    }
    const auto root = deserializeUint32(pool.fetchRead(tree.metadataPageId()).bytes().data() + 12);
    const auto fence = [&] { return deserializeUint32(pool.fetchRead(root).bytes().data() + 16); };
    check(fence() == 3, "Initial separator is the first key in the right leaf");
    check(tree.erase(3) && !tree.erase(3) && !tree.find(3), "Delete and repeat deletion");
    check(fence() == 4 && tree.find(4) == RID{4, 0}, "Repair the right leaf's separator");
    check(tree.erase(4) && fence() == 4, "Keep routing boundary for an empty leaf");
    const auto pages = disk.getPageCount();
    check(tree.insert(3, {30, 1}) && tree.insert(4, {40, 1}), "Reinsert on both sides of the fence");
    check(disk.getPageCount() == pages, "Reinsert into retained nodes");
    check(tree.range(2, 4) == std::vector<BPlusTree::Entry>{{2, {2, 0}}, {3, {30, 1}}, {4, {40, 1}}},
          "Range is ordered after repairing separators and reinserting");
    for (int key = 1; key <= 4; ++key) {
        check(tree.erase(key), "Delete every key");
    }
    check(tree.range(0, 5).empty() && !tree.find(2), "An all-deleted tree still routes lookups");
    check(tree.insert(-5, {1, 7}) && tree.insert(10, {2, 7}), "Refill both empty leaves");
    check(tree.range(-5, 10) == std::vector<BPlusTree::Entry>{{-5, {1, 7}}, {10, {2, 7}}},
          "Sparse nodes keep valid leaf links");
    check(disk.getPageCount() == pages, "Refilling sparse nodes does not grow the file");
}

void testReferenceModel() {
    TempFile file;
    DiskManager disk(file.path());
    BufferPoolManager pool(disk, 3);
    auto tree = BPlusTree::create(pool, {3, 4});
    std::map<BPlusTree::Key, RID> reference;
    std::mt19937 random(606);
    constexpr BPlusTree::Key min = -100;
    constexpr BPlusTree::Key max = 100;
    const auto randomKey = [&] { return min + static_cast<int>(random() % 201); };
    for (int step = 0; step < 1200; ++step) {
        const auto key = randomKey();
        if (random() % 3 == 0) {
            check(tree.erase(key) == (reference.erase(key) != 0), "Reference deletion result");
        } else {
            const RID rid{static_cast<PageId>(step), static_cast<std::uint16_t>(step % 7)};
            check(tree.insert(key, rid) == reference.emplace(key, rid).second, "Reference insertion result");
        }
        const auto found = reference.find(key);
        const auto expected = found == reference.end() ? std::nullopt : std::optional<RID>(found->second);
        check(tree.find(key) == expected, "Reference point lookup");

        const auto endpoint = randomKey();
        const auto lower = step % 8 == 0 ? min : std::min(key, endpoint);
        const auto upper = step % 8 == 0 ? max : std::max(key, endpoint);
        std::vector<BPlusTree::Entry> rows;
        for (auto it = reference.lower_bound(lower); it != reference.upper_bound(upper); ++it) {
            rows.push_back({it->first, it->second});
        }
        check(tree.range(lower, upper) == rows, "Reference range lookup");
    }
}

void testPhysicalCapacities() {
    TempFile file;
    DiskManager disk(file.path());
    BufferPoolManager pool(disk, 3);
    auto tree = BPlusTree::create(pool);
    for (int key = 0; key < 408; ++key) {
        check(tree.insert(key, {10, 0}), "Fill a default-capacity leaf");
    }
    check(disk.getPageCount() == 2 && tree.insert(408, {11, 0}), "Split on the 409th entry");
    check(tree.range(0, 408).size() == 409 && tree.find(408) == RID{11, 0}, "Read a full-sized leaf split");

    auto wide = BPlusTree::create(pool, {2, 510});
    for (int key = 0; key < 513; ++key) {
        check(wide.insert(key, {static_cast<PageId>(key), 0}), "Fill and split a wide internal node");
    }
    const auto root = deserializeUint32(pool.fetchRead(wide.metadataPageId()).bytes().data() + 12);
    const auto child = deserializeUint32(pool.fetchRead(root).bytes().data() + 12);
    check(deserializeUint16(pool.fetchRead(child).bytes().data() + 8) == 0, "Wide root grew another level");
    check(wide.range(0, 512).size() == 513 && wide.find(512) == RID{512, 0}, "Read a wide internal split");
}

void testReopenWithHeap() {
    TempFile file;
    const TupleLayout layout{ColumnType::Int32, ColumnType::Varchar};
    const auto row = [](std::int32_t key) -> Tuple { return {key, std::string(1600, 'x')}; };
    PageId heapRoot{};
    PageId indexId{};
    {
        DiskManager disk(file.path());
        BufferPoolManager pool(disk, 1);
        auto heap = TableHeap::create(pool);
        auto index = BPlusTree::create(pool, {3, 3});
        heapRoot = heap.rootPageId();
        indexId = index.metadataPageId();
        for (std::int32_t key = -6; key <= 6; ++key) {
            const auto rid = heap.insert(serializeTuple(row(key), layout));
            check(index.insert(key, rid), "Index a heap tuple");
        }
        const auto deleted = index.find(0).value();
        check(index.erase(0) && heap.erase(deleted), "Remove index entry and heap row explicitly");
        pool.flushAll();
        disk.sync();
    }
    {
        DiskManager disk(file.path());
        BufferPoolManager pool(disk, 1);
        const auto heap = TableHeap::open(pool, heapRoot);
        const auto index = BPlusTree::open(pool, indexId);
        check(!index.find(0) && index.range(-6, 6).size() == 12, "Deletion persisted across reopen");
        for (const auto& entry : index.range(-6, 6)) {
            check(index.find(entry.key) == entry.rid, "Reopen resolves indexed point lookup");
            check(deserializeTuple(heap.fetch(entry.rid), layout) == row(entry.key),
                  "Reopened index RID resolves to the correct table tuple");
        }
    }
}

void testCorruptOwnershipAndLeafCycle() {
    TempFile file;
    DiskManager disk(file.path());
    BufferPoolManager pool(disk, 1);
    auto tree = BPlusTree::create(pool, {2, 2});
    for (int key = 0; key < 3; ++key) {
        check(tree.insert(key, {12, 3}), "Prepare two linked leaves");
    }
    const auto root = deserializeUint32(pool.fetchRead(tree.metadataPageId()).bytes().data() + 12);
    const auto left = deserializeUint32(pool.fetchRead(root).bytes().data() + 12);
    const auto right = deserializeUint32(pool.fetchRead(left).bytes().data() + 12);
    {
        auto page = pool.fetchWrite(right);
        serializeUint16(3, page.mutableBytes().data() + 8);
        serializeUint32(left, page.mutableBytes().data() + 12);
    }
    expectThrows<std::runtime_error>([&] { tree.range(0, 10); }, "Accepted a cyclic leaf chain");
    {
        auto page = pool.fetchWrite(left);
        serializeUint32(root, page.mutableBytes().data() + 4);
    }
    expectThrows<std::runtime_error>([&] { tree.find(0); }, "Accepted another owner's node");
}

} // namespace

int main() {
    try {
        testCreateAndOpen();
        testSplitsAndRange();
        testDeletionAndSparseRouting();
        testReferenceModel();
        testPhysicalCapacities();
        testReopenWithHeap();
        testCorruptOwnershipAndLeafCycle();
        std::cout << "All B+ tree tests passed\n";
        return EXIT_SUCCESS;
    } catch (const std::exception& error) {
        std::cerr << "FAILED: " << error.what() << '\n';
        return EXIT_FAILURE;
    }
}
