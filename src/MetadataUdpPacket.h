#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>

namespace metadataUdp {
constexpr size_t textLimit = 511;
constexpr size_t headerSize = 16;
constexpr size_t artworkIdSize = 16;
constexpr size_t extendedHeaderSize = headerSize + artworkIdSize + 4;
constexpr size_t packetLimit = extendedHeaderSize + 2 * textLimit;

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
  const uint8_t* artwork;
  uint32_t track;
};

inline bool decode(const uint8_t* bytes, size_t size, Packet& packet) {
  if (size < headerSize || size > packetLimit) return false;
  const bool extended = memcmp(bytes, "AWM2", 4) == 0;
  if (!extended && memcmp(bytes, "AWM1", 4)) return false;
  const size_t header = extended ? extendedHeaderSize : headerSize;
  const size_t titleSize = (size_t(bytes[12]) << 8) | bytes[13];
  const size_t artistSize = (size_t(bytes[14]) << 8) | bytes[15];
  if (titleSize > textLimit || artistSize > textLimit || header + titleSize + artistSize != size ||
      memchr(bytes + header, '\0', size - header)) return false;
  packet = {read32(bytes + 4), read32(bytes + 8), bytes + header, titleSize,
            bytes + header + titleSize, artistSize, extended ? bytes + headerSize : nullptr,
            extended ? read32(bytes + headerSize + artworkIdSize) : 0};
  return true;
}
}  // namespace metadataUdp
