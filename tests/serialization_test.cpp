
    
  
#include "common/serialization.hpp"

#include <algorithm>
#include <cstdlib>
#include <iostream>
#include <limits>

using namespace minidb;

void check(bool condition, const char* message) {
    if (!condition) {
        std::cerr << "FAILED: " << message << '\n';
        std::exit(EXIT_FAILURE);
    }
}

void testUint16() {
    uint8_t buffer[2];
    const uint16_t values[] = {0, 1, 255, 256, 300, 65535};
    for (uint16_t value : values) {
        serializeUint16(value, buffer);
        check(deserializeUint16(buffer) == value, "uint16 round trip");
    }
    const uint8_t expected[] = {0x34, 0x12};
    serializeUint16(0x1234, buffer);
    check(std::equal(buffer, buffer + 2, expected), "uint16 encoding");
    check(deserializeUint16(expected) == 0x1234, "uint16 decoding");
    std::cout << "Uint16 tests passed\n";
}

void testUint32() {
    uint8_t buffer[4];
    const uint32_t values[] = {0, 1, 255, 256, 300, 65535, 65536,
                              std::numeric_limits<uint32_t>::max()};
    for (uint32_t value : values) {
        serializeUint32(value, buffer);
        check(deserializeUint32(buffer) == value, "uint32 round trip");
    }
    const uint8_t expected[] = {0x78, 0x56, 0x34, 0x12};
    serializeUint32(0x12345678, buffer);
    check(std::equal(buffer, buffer + 4, expected), "uint32 encoding");
    check(deserializeUint32(expected) == 0x12345678, "uint32 decoding");
    std::cout << "Uint32 tests passed\n";
}

void testUint64() {
    uint8_t buffer[8];
    const uint64_t values[] = {0, 1, 255, 256, 65536, 4294967296ULL,
                              std::numeric_limits<uint64_t>::max()};
    for (uint64_t value : values) {
        serializeUint64(value, buffer);
        check(deserializeUint64(buffer) == value, "uint64 round trip");
    }
    const uint8_t expected[] = {0xEF, 0xCD, 0xAB, 0x89, 0x67, 0x45, 0x23, 0x01};
    serializeUint64(0x0123456789ABCDEFULL, buffer);
    check(std::equal(buffer, buffer + 8, expected), "uint64 encoding");
    check(deserializeUint64(expected) == 0x0123456789ABCDEFULL, "uint64 decoding");
    std::cout << "Uint64 tests passed\n";
}

void testByteOrder() {
    uint8_t buffer[4];
    const uint8_t expected[] = {0x2C, 0x01, 0x00, 0x00};
    serializeUint32(300, buffer);
    check(std::equal(buffer, buffer + 4, expected), "little-endian byte order");
    std::cout << "Little-endian byte order test passed\n";
}

int main() {
    testUint16();
    testUint32();
    testUint64();
    testByteOrder();
    std::cout << "All serialization tests passed\n";
    return EXIT_SUCCESS;
}

