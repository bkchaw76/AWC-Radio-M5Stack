#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>

namespace metadataUdp {
constexpr size_t textLimit = 511;
constexpr size_t headerSize = 16;
constexpr size_t packetLimit = headerSize + 2 * textLimit;

inline uint32_t read32(const uint8_t* p) {
  return (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) | (uint32_t(p[2]) << 8) | p[3];
}

inline void write32(uint8_t* p, uint32_t value) {
  for (unsigned i = 0; i < 4; ++i) p[i] = uint8_t(value >> (24 - i * 8));
}

inline bool newer(uint32_t value, uint32_t previous) {
  const uint32_t step = value - previous;
  return step != 0 && step < 0x80000000u;
}

struct Packet {
  uint32_t token;
  uint32_t sequence;
  const uint8_t* title;
  size_t titleSize;
  const uint8_t* artist;
  size_t artistSize;
};

inline bool decode(const uint8_t* bytes, size_t size, Packet& packet) {
  if (size < headerSize || size > packetLimit || memcmp(bytes, "AWM1", 4)) return false;
  const size_t titleSize = (size_t(bytes[12]) << 8) | bytes[13];
  const size_t artistSize = (size_t(bytes[14]) << 8) | bytes[15];
  if (titleSize > textLimit || artistSize > textLimit || headerSize + titleSize + artistSize != size ||
      memchr(bytes + headerSize, '\0', size - headerSize)) return false;
  packet = {read32(bytes + 4), read32(bytes + 8), bytes + headerSize, titleSize,
            bytes + headerSize + titleSize, artistSize};
  return true;
}
}  // namespace metadataUdp
