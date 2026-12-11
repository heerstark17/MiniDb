


    
  
#pragma once

#include <cstdint>

namespace minidb {

void serializeUint16(uint16_t value, uint8_t* buffer);
void serializeUint32(uint32_t value, uint8_t* buffer);
void serializeUint64(uint64_t value, uint8_t* buffer);


uint16_t deserializeUint16(const uint8_t* buffer);
uint32_t deserializeUint32(const uint8_t* buffer);
uint64_t deserializeUint64(const uint8_t* buffer);

} 