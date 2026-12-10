#pragma once

#include "MetadataUdpPacket.h"

namespace udpArtwork {
constexpr size_t chunkSize = 1024;
constexpr size_t maxChunks = 24;
constexpr size_t limit = maxChunks * chunkSize;
constexpr size_t idSize = metadataUdp::artworkIdSize;
constexpr size_t requestSize = 29;
constexpr size_t headerSize = 35;
constexpr size_t packetLimit = headerSize + chunkSize;

inline uint32_t crc32(uint32_t crc, const uint8_t* bytes, size_t size) {
  crc = ~crc;
  while (size--) {
    crc ^= *bytes++;
    for (unsigned i = 0; i < 8; ++i) crc = (crc >> 1) ^ (0xedb88320u & (0u - (crc & 1u)));
  }
  return ~crc;
}

struct Image {
  uint8_t bytes[limit];
  uint8_t id[idSize] = {};
  uint32_t nonce = 0;
  uint32_t mask = 0;
  uint32_t crc = 0;
  size_t size = 0;

  void reset(const uint8_t* identifier, uint32_t generation) {
    memcpy(id, identifier, idSize);
    nonce = generation;
    mask = crc = 0;
    size = 0;
  }

  unsigned missing() const {
    const unsigned chunks = size ? (size + chunkSize - 1) / chunkSize : 1;
    for (unsigned i = 0; i < chunks; ++i) {
      if (!(mask & (1u << i))) return i;
    }
    return maxChunks;
  }

  bool accept(const uint8_t* packet, size_t length, uint32_t token) {
    if (length <= headerSize || length > packetLimit || memcmp(packet, "AWA1", 4) ||
        metadataUdp::read32(packet + 4) != token || memcmp(packet + 8, id, idSize) ||
        metadataUdp::read32(packet + 24) != nonce) return false;
    const size_t total = (size_t(packet[28]) << 8) | packet[29];
    const uint32_t checksum = metadataUdp::read32(packet + 30);
    const unsigned index = packet[34];
    const size_t offset = index * chunkSize;
    if (total < 4 || total > limit || offset >= total || (size && (total != size || checksum != crc))) return false;
    const size_t payload = total - offset < chunkSize ? total - offset : chunkSize;
    if (length != headerSize + payload || (mask & (1u << index))) return false;
    size = total;
    crc = checksum;
    memcpy(bytes + offset, packet + headerSize, payload);
    mask |= 1u << index;
    return true;
  }
};
}  // namespace udpArtwork
