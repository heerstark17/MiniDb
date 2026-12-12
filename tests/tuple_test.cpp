
#include "storage/tuple.hpp"
#include "storage/disk_manager.hpp"

#include <algorithm>
#include <array>
#include <cassert>
#include <cstdlib>
#include <iomanip>
#include <iostream>
#include <stdexcept>
#include <unistd.h>

using namespace minidb;

int main() {

    TupleLayout layout = {
        ColumnType::Int32,
        ColumnType::Varchar,
        ColumnType::Float32
    };

    Tuple student = {
        std::int32_t{101},
        std::string("Heer"),
        9.925f
    };

    // TEST 1: Serialization

    auto bytes = serializeTuple(student, layout);

    assert(bytes.size() == 14);

    std::cout << "Serialized size: "
              << bytes.size() << " bytes\n";

    std::cout << "Serialized bytes: ";

    for (auto byte : bytes) {
        std::cout << std::hex
                  << std::setw(2)
                  << std::setfill('0')
                  << static_cast<int>(byte)
                  << " ";
    }

    std::cout << std::dec << "\n";


    // TEST 2: Deserialization

    Tuple restored = deserializeTuple(
        bytes, layout
    );

    assert(restored == student);

    std::cout << "ID: "
              << std::get<std::int32_t>(restored[0])
              << "\n";

    std::cout << "Name: "
              << std::get<std::string>(restored[1])
              << "\n";

    std::cout << "CGPA: "
              << std::get<float>(restored[2])
              << "\n";


    // TEST 3: Variable-length strings

    Tuple second = {
        std::int32_t{102},
        std::string("Akash"),
        9.2f
    };

    auto secondBytes = serializeTuple(
        second, layout
    );

    assert(secondBytes.size() == 15);

    assert(
        deserializeTuple(secondBytes, layout)
        == second
    );

    std::cout << "Variable-length test passed\n";


    // TEST 4: Empty strings and negative numbers

    Tuple third = {
        std::int32_t{-101},
        std::string(""),
        -3.5f
    };

    assert(
        deserializeTuple(
            serializeTuple(third, layout),
            layout
        ) == third
    );

    std::cout << "Boundary test passed\n";


    // TEST 5: Truncated tuple

    auto corrupted = bytes;
    corrupted.pop_back();

    bool rejected = false;

    try {
        deserializeTuple(corrupted, layout);
    } catch (const std::runtime_error&) {
        rejected = true;
    }

    assert(rejected);

    std::cout << "Corruption test passed\n";


    // TEST 6: Persistence through Disk Manager

    char path[] = "/tmp/minidb-tuple-XXXXXX";

    int fd = mkstemp(path);

    if (fd < 0) {
        throw std::runtime_error(
            "Could not create temporary file"
        );
    }

    close(fd);

    struct Cleanup {
        const char* path;
        ~Cleanup() { unlink(path); }
    } cleanup{path};

    PageId pageId;

    {
        DiskManager disk(path);

        pageId = disk.allocatePage();

        std::array<
            std::uint8_t, PAGE_SIZE
        > page{};

        std::copy(
            bytes.begin(),
            bytes.end(),
            page.begin()
        );

        disk.writePage(pageId, page.data());

        disk.sync();
    }

    // Reopen the database

    {
        DiskManager disk(path);

        std::array<
            std::uint8_t, PAGE_SIZE
        > page{};

        disk.readPage(pageId, page.data());

        Tuple fromDisk = deserializeTuple(
            std::span<const std::uint8_t>(
                page.data(), bytes.size()
            ),
            layout
        );

        assert(fromDisk == student);
    }

    std::cout << "Disk persistence test passed\n";

    std::cout << "All tuple tests passed!\n";

    return 0;
}
