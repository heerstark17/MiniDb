#include "sql/executor.hpp"
#include "storage/buffer_pool_manager.hpp"

#include <charconv>
#include <cstdlib>
#include <iomanip>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <type_traits>
#include <unistd.h>

namespace {

using namespace minidb;
using namespace minidb::sql;

std::size_t parseFrames(std::string_view text) {
    std::size_t frames{};
    const auto end = text.data() + text.size();
    const auto parsed = std::from_chars(text.data(), end, frames);
    if (parsed.ec != std::errc{} || parsed.ptr != end || frames == 0) {
        throw std::invalid_argument("Buffer frame count must be a positive integer");
    }
    return frames;
}

void printString(std::string_view value) {
    for (const char ch : value) {
        switch (ch) {
        case '\\': std::cout << "\\\\"; break;
        case '\t': std::cout << "\\t"; break;
        case '\n': std::cout << "\\n"; break;
        case '\r': std::cout << "\\r"; break;
        case '\0': std::cout << "\\0"; break;
        default: std::cout << ch; break;
        }
    }
}

void printResult(const Result& result) {
    const auto* query = std::get_if<QueryResult>(&result);
    if (!query) {
        std::cout << "OK (" << std::get<std::size_t>(result) << " affected)\n";
        return;
    }

    for (std::size_t i = 0; i < query->columns.size(); ++i) {
        if (i != 0) std::cout << '\t';
        std::cout << query->columns[i];
    }
    std::cout << '\n';
    for (const auto& row : query->rows) {
        for (std::size_t i = 0; i < row.size(); ++i) {
            if (i != 0) std::cout << '\t';
            std::visit([](const auto& field) {
                if constexpr (std::is_same_v<std::decay_t<decltype(field)>, std::string>) {
                    printString(field);
                } else {
                    std::cout << field;
                }
            }, row[i]);
        }
        std::cout << '\n';
    }
}

bool run(Catalog& catalog) {
    const bool interactive = ::isatty(STDIN_FILENO) != 0;
    bool success = true;
    std::string line;
    std::size_t lineNumber = 0;
    while (true) {
        if (interactive) std::cout << "minidb> " << std::flush;
        if (!std::getline(std::cin, line)) break;
        ++lineNumber;
        constexpr std::string_view whitespace = " \t\r\f\v";
        const auto start = line.find_first_not_of(whitespace);
        if (start == std::string::npos) continue;
        const auto end = line.find_last_not_of(whitespace);
        const auto input = std::string_view(line).substr(start, end - start + 1);
        if (input == ".exit") break;
        try {
            printResult(execute(catalog, parse(input)));
        } catch (const std::exception& error) {
            std::cerr << "Line " << lineNumber << ": " << error.what() << '\n';
            success = false;
        }
    }
    return success;
}

} // namespace

int main(int argc, char** argv) {
    if (argc < 2 || argc > 3) {
        std::cerr << "Usage: minidb_cli DATABASE [BUFFER_FRAMES]\n";
        return EXIT_FAILURE;
    }
    try {
        const auto frames = argc == 3 ? parseFrames(argv[2]) : 64;
        DiskManager disk(argv[1]);
        BufferPoolManager pool(disk, frames);
        // This CLI creates the catalog first, so the root of its files is page zero.
        auto catalog = disk.getPageCount() == 0 ? Catalog::create(pool) : Catalog::open(pool, 0);
        std::cout << std::setprecision(std::numeric_limits<float>::max_digits10);
        const bool success = run(catalog);
        pool.flushAll();
        disk.sync();
        if (std::cin.bad() || !std::cout) throw std::runtime_error("Terminal or stream I/O failed");
        return success ? EXIT_SUCCESS : EXIT_FAILURE;
    } catch (const std::exception& error) {
        std::cerr << "MiniDB: " << error.what() << '\n';
        return EXIT_FAILURE;
    }
}
