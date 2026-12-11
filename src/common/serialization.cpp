
    
  
#include "common/serialization.hpp"

namespace minidb {

void serializeUint16(uint16_t value, uint8_t* buffer) {
    for (int i = 0; i < 2; ++i) {
        buffer[i] = static_cast<uint8_t>((value >> (8 * i)) & 0xFFu);
    }
}

void serializeUint32(uint32_t value, uint8_t* buffer) {
    for (int i = 0; i < 4; ++i) {
        buffer[i] = static_cast<uint8_t>((value >> (8 * i)) & 0xFFu);
    }
}

void serializeUint64(uint64_t value, uint8_t* buffer) {
    for (int i = 0; i < 8; ++i) {
        buffer[i] = static_cast<uint8_t>((value >> (8 * i)) & 0xFFu);
    }
}

uint16_t deserializeUint16(const uint8_t* buffer) {
    uint16_t value = 0;
    for (int i = 0; i < 2; ++i) {
        value = static_cast<uint16_t>(value | (static_cast<uint16_t>(buffer[i]) << (8 * i)));
    }
    return value;
}

uint32_t deserializeUint32(const uint8_t* buffer) {
    uint32_t value = 0;
    for (int i = 0; i < 4; ++i) {
        value |= static_cast<uint32_t>(buffer[i]) << (8 * i);
    }
    return value;
}

uint64_t deserializeUint64(const uint8_t* buffer) {
    uint64_t value = 0;
    for (int i = 0; i < 8; ++i) {
        value |= static_cast<uint64_t>(buffer[i]) << (8 * i);
    }
    return value;
}

} 

