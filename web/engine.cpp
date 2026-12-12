#include "sql/session.hpp"

#include <chrono>
#include <cmath>
#include <iomanip>
#include <iostream>
#include <limits>
#include <sstream>
#include <stdexcept>

namespace {

using namespace minidb;

// The bridge receives a decimal UTF-8 byte count, newline, then the SQL bytes.
// A zero length requests catalog metadata. Each response occupies one line.
void stringValue(std::ostream& out, std::string_view text) {
    constexpr char hex[] = "0123456789abcdef";
    out << '"';
    for (unsigned char ch : text) {
        if (ch == '"' || ch == '\\') out << '\\' << ch;
        else if (ch < 32) out << "\\u00" << hex[ch >> 4] << hex[ch & 15];
        else out << ch;
    }
    out << '"';
}

template <class Range, class Emit>
void array(std::ostream& out, const Range& range, Emit emit) {
    out << '[';
    bool first = true;
    for (const auto& item : range) {
        if (!first) out << ',';
        emit(item);
        first = false;
    }
    out << ']';
}

void catalog(std::ostream& out, sql::Session& session) {
    const auto tables = session.listTables();
    out << "{\"tables\":";
    array(out, tables, [&](const TableDefinition& table) {
        out << "{\"name\":";
        stringValue(out, table.name);
        out << ",\"root\":" << table.heapRoot << ",\"columns\":";
        array(out, table.schema.columns(), [&](const Column& column) {
            out << "{\"name\":";
            stringValue(out, column.name);
            out << ",\"type\":";
            switch (column.type) {
            case ColumnType::Int32: stringValue(out, "INT32"); break;
            case ColumnType::Float32: stringValue(out, "FLOAT32"); break;
            case ColumnType::Varchar: stringValue(out, "VARCHAR"); break;
            }
            out << '}';
        });
        if (table.index) {
            out << ",\"index\":{\"name\":";
            stringValue(out, table.index->name);
            out << ",\"column\":";
            stringValue(out, table.schema.columns().at(table.index->column).name);
            out << ",\"page\":" << table.index->metadataPage << '}';
        }
        out << '}';
    });
    out << '}';
}

void execute(std::ostream& out, sql::Session& session, const std::string& input) {
    sql::StatementMetrics metrics;
    const auto start = std::chrono::steady_clock::now();
    const auto result = session.execute(input, &metrics);
    const std::chrono::duration<double, std::milli> elapsed = std::chrono::steady_clock::now() - start;
    out << "{\"ms\":" << elapsed.count() << ",\"active\":" << std::boolalpha << session.inTransaction()
        << ",\"hits\":" << metrics.hits << ",\"misses\":" << metrics.misses
        << ",\"reads\":" << metrics.diskReads << ",\"pages\":" << metrics.pageCount << ",\"frames\":";
    array(out, metrics.frames, [&](const BufferPoolManager::FrameInfo& frame) {
        if (!frame.pageId) out << "null";
        else out << "{\"id\":" << *frame.pageId << ",\"dirty\":" << frame.dirty << '}';
    });
    if (const auto* query = std::get_if<sql::QueryResult>(&result)) {
        out << ",\"count\":" << query->rows.size() << ",\"columns\":";
        array(out, query->columns, [&](const auto& name) { stringValue(out, name); });
        out << ",\"rows\":";
        const auto count = std::min<std::size_t>(query->rows.size(), 10000);
        array(out, std::span(query->rows).first(count), [&](const Tuple& row) {
            array(out, row, [&](const Value& value) {
                if (const auto* text = std::get_if<std::string>(&value)) stringValue(out, *text);
                else if (const auto* number = std::get_if<float>(&value)) {
                    if (std::isfinite(*number)) out << std::setprecision(std::numeric_limits<float>::max_digits10) << *number;
                    else stringValue(out, std::to_string(*number));
                } else out << std::get<std::int32_t>(value);
            });
        });
    } else {
        out << ",\"count\":" << std::get<std::size_t>(result);
    }
    out << '}';
}

} // namespace

int main(int argc, char** argv) {
    try {
        if (argc != 3) throw std::invalid_argument("Expected database path and frame count");
        sql::Session session(argv[1], std::stoul(argv[2]));
        std::size_t length;
        while (std::cin >> length) {
            if (std::cin.get() != '\n' || length > 65536) throw std::runtime_error("Invalid request length");
            std::string input(length, '\0');
            if (!std::cin.read(input.data(), length)) throw std::runtime_error("Incomplete request");
            std::ostringstream response;
            try {
                if (length == 0) catalog(response, session);
                else execute(response, session, input);
                std::cout << response.view();
            } catch (const std::exception& error) {
                std::cout << "{\"error\":";
                stringValue(std::cout, error.what());
                std::cout << ",\"fatal\":" << std::boolalpha << session.requiresRecovery() << '}';
            }
            std::cout << '\n' << std::flush;
            if (session.requiresRecovery()) return 1;
        }
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
