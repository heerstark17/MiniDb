
#pragma once

#include <cstdint>
#include <span>
#include <string>
#include <variant>
#include <vector>

namespace minidb {

enum class ColumnType {
    Int32,
    Varchar,
    Float32
};

using Value = std::variant<
    std::int32_t,
    std::string,
    float
>;

using Tuple = std::vector<Value>;

using TupleLayout = std::vector<ColumnType>;

std::vector<std::uint8_t> serializeTuple(
    const Tuple& tuple,
    const TupleLayout& layout
);

Tuple deserializeTuple(
    std::span<const std::uint8_t> bytes,
    const TupleLayout& layout
);

} // namespace minidb
