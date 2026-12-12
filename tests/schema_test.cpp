#include "catalog/schema.hpp"

#include <cstdlib>
#include <iostream>
#include <stdexcept>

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

void testSchema() {
    const Schema schema({{"id", ColumnType::Int32}, {"name_2", ColumnType::Varchar},
                         {"Score", ColumnType::Float32}});
    check(schema.layout() == TupleLayout{ColumnType::Int32, ColumnType::Varchar, ColumnType::Float32},
          "Layout preserves declared column order");
    check(schema.columnIndex("name_2") == 1 && schema.columnIndex("Score") == 2,
          "Resolve column names to tuple positions");
    expectThrows<std::out_of_range>([&] { schema.columnIndex("score"); }, "Names should be case-sensitive");
    const Tuple row{std::int32_t{12}, std::string{"Mira"}, 1.5f};
    check(deserializeTuple(serializeTuple(row, schema.layout()), schema.layout()) == row,
          "Schema uses the existing tuple format");

    expectThrows<std::invalid_argument>([] { Schema({}); }, "Accepted empty schema");
    expectThrows<std::invalid_argument>([] { Schema({{"9id", ColumnType::Int32}}); }, "Accepted invalid name");
    expectThrows<std::invalid_argument>([] {
        Schema({{"a", ColumnType::Int32}, {"a", ColumnType::Float32}});
    }, "Accepted duplicate name");
    expectThrows<std::invalid_argument>([] {
        Schema({{"a", static_cast<ColumnType>(999)}});
    }, "Accepted unknown column type");
    check(isValidIdentifier(std::string(255, 'a')) && !isValidIdentifier(std::string(256, 'a')),
          "Identifier length boundary");
}

} // namespace

int main() {
    try {
        testSchema();
        std::cout << "All schema tests passed\n";
        return EXIT_SUCCESS;
    } catch (const std::exception& error) {
        std::cerr << "FAILED: " << error.what() << '\n';
        return EXIT_FAILURE;
    }
}
