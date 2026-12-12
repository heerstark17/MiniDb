
#include "storage/tuple.hpp"
#include "common/serialization.hpp"

#include <bit>
#include <cstddef>
#include <limits>
#include <stdexcept>

namespace minidb {

namespace {

static_assert(
    sizeof(float) == 4 &&
    std::numeric_limits<float>::is_iec559,
    "MiniDB requires IEEE 754 binary32 floats"
);

void append16(
    std::vector<std::uint8_t>& bytes,
    std::uint16_t value
) {
    const auto offset = bytes.size();

    bytes.resize(offset + 2);

    serializeUint16(
        value, bytes.data() + offset
    );
}

void append32(
    std::vector<std::uint8_t>& bytes,
    std::uint32_t value
) {
    const auto offset = bytes.size();

    bytes.resize(offset + 4);

    serializeUint32(
        value, bytes.data() + offset
    );
}

void requireBytes(
    std::span<const std::uint8_t> bytes,
    std::size_t offset,
    std::size_t count
) {
    if (offset > bytes.size() ||
        count > bytes.size() - offset) {

        throw std::runtime_error(
            "Truncated tuple"
        );
    }
}

} // anonymous namespace


// SERIALIZATION

std::vector<std::uint8_t> serializeTuple(
    const Tuple& tuple,
    const TupleLayout& layout
) {
    if (tuple.size() != layout.size()) {
        throw std::invalid_argument(
            "Tuple field count does not match layout"
        );
    }

    std::vector<std::uint8_t> bytes;

    for (std::size_t i = 0;
         i < layout.size(); ++i) {

        switch (layout[i]) {

        case ColumnType::Int32: {
            const auto* value =
                std::get_if<std::int32_t>(&tuple[i]);

            if (!value) {
                throw std::invalid_argument(
                    "Expected INT field"
                );
            }

            append32(
                bytes,
                std::bit_cast<std::uint32_t>(*value)
            );

            break;
        }

        case ColumnType::Varchar: {
            const auto* value =
                std::get_if<std::string>(&tuple[i]);

            if (!value) {
                throw std::invalid_argument(
                    "Expected VARCHAR field"
                );
            }

            if (value->size() >
                std::numeric_limits<
                    std::uint16_t
                >::max()) {

                throw std::length_error(
                    "VARCHAR exceeds 65535 bytes"
                );
            }

            // Store string length first
            append16(
                bytes,
                static_cast<std::uint16_t>(
                    value->size()
                )
            );

            // Store actual characters
            bytes.insert(
                bytes.end(),
                value->begin(),
                value->end()
            );

            break;
        }

        case ColumnType::Float32: {
            const auto* value =
                std::get_if<float>(&tuple[i]);

            if (!value) {
                throw std::invalid_argument(
                    "Expected FLOAT field"
                );
            }

            append32(
                bytes,
                std::bit_cast<std::uint32_t>(*value)
            );

            break;
        }

        default:
            throw std::invalid_argument(
                "Unknown column type"
            );
        }
    }

    return bytes;
}


// DESERIALIZATION

Tuple deserializeTuple(
    std::span<const std::uint8_t> bytes,
    const TupleLayout& layout
) {
    Tuple tuple;

    tuple.reserve(layout.size());

    std::size_t offset = 0;

    for (const auto type : layout) {

        switch (type) {

        case ColumnType::Int32: {

            requireBytes(bytes, offset, 4);

            auto value = deserializeUint32(
                bytes.data() + offset
            );

            tuple.emplace_back(
                std::bit_cast<std::int32_t>(value)
            );

            offset += 4;

            break;
        }

        case ColumnType::Varchar: {

            // Read string length
            requireBytes(bytes, offset, 2);

            const auto length = deserializeUint16(
                bytes.data() + offset
            );

            offset += 2;

            // Read actual string
            requireBytes(bytes, offset, length);

            tuple.emplace_back(
                std::string(
                    reinterpret_cast<const char*>(
                        bytes.data() + offset
                    ),
                    length
                )
            );

            offset += length;

            break;
        }

        case ColumnType::Float32: {

            requireBytes(bytes, offset, 4);

            auto value = deserializeUint32(
                bytes.data() + offset
            );

            tuple.emplace_back(
                std::bit_cast<float>(value)
            );

            offset += 4;

            break;
        }

        default:
            throw std::invalid_argument(
                "Unknown column type"
            );
        }
    }

    if (offset != bytes.size()) {
        throw std::runtime_error(
            "Unexpected trailing bytes in tuple"
        );
    }

    return tuple;
}

} // namespace minidb
