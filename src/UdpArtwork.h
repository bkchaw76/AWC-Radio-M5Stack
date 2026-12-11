#pragma once

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#ifndef AWC_UDP_ARTWORK
#define AWC_UDP_ARTWORK 0
#endif

namespace artworkUdp {

constexpr size_t idSize = 16;
constexpr size_t chunkSize = 1024;
constexpr size_t imageLimit = 24 * chunkSize;
constexpr size_t offerHeader = 36;
constexpr size_t chunkHeader = 35;
constexpr size_t requestSize = 29;
constexpr size_t offerLimit = offerHeader + 2 * 511;
constexpr size_t packetLimit = chunkHeader + chunkSize;

inline uint32_t read32(const uint8_t* p) {
  return uint32_t(p[0]) << 24 | uint32_t(p[1]) << 16 | uint32_t(p[2]) << 8 | p[3];
}

inline void write32(uint8_t* p, uint32_t n) {
  p[0] = uint8_t(n >> 24);
  p[1] = uint8_t(n >> 16);
  p[2] = uint8_t(n >> 8);
  p[3] = uint8_t(n);
}

inline bool newer(uint32_t value, uint32_t previous) {
  return value != previous && value - previous < 0x80000000u;
}

struct Offer {
  uint32_t sequence;
  const uint8_t* id;
  const uint8_t* title;
  const uint8_t* artist;
  size_t titleSize;
  size_t artistSize;
};

inline bool decodeOffer(const uint8_t* p, size_t len, uint32_t token, Offer& out) {
  if (len < offerHeader || len > offerLimit || memcmp(p, "AWM2", 4) || read32(p + 4) != token)
    return false;
  const size_t t = (size_t(p[12]) << 8) | p[13];
  const size_t a = (size_t(p[14]) << 8) | p[15];
  if (t > 511 || a > 511 || t + a + offerHeader != len) return false;
  if (memchr(p + offerHeader, 0, t + a)) return false;
  out = {read32(p + 8), p + 16, p + offerHeader, p + offerHeader + t, t, a};
  return true;
}

inline bool validId(const uint8_t* id) {
  const uint8_t blank[idSize] = {};
  return memcmp(id, blank, idSize) != 0;
}

inline bool sameText(const uint8_t* wire, size_t bytes, const char* heard, bool positioned) {
  // The positioned Singapore server uses a UTF-8-safe 112-byte text limit.
  if (positioned && bytes > 112) {
    bytes = 112;
    while (bytes && (wire[bytes] & 0xc0) == 0x80) --bytes;
  }
  return bytes && bytes == strlen(heard) && memcmp(wire, heard, bytes) == 0;
}

inline uint32_t crc32(uint32_t crc, const uint8_t* p, size_t len) {
  crc = ~crc;
  while (len--) {
    crc ^= *p++;
    for (unsigned bit = 0; bit < 8; ++bit) crc = (crc >> 1) ^ (0xedb88320u & (0u - (crc & 1u)));
  }
  return ~crc;
}

struct Assembly {
  uint8_t bytes[imageLimit];
  uint8_t id[idSize] = {};
  size_t size = 0, received = 0;
  uint32_t expectedCrc = 0, crc = 0;

  void begin(const uint8_t* identifier) {
    memcpy(id, identifier, idSize);
    size = received = 0;
    expectedCrc = crc = 0;
  }

  unsigned next() const { return received / chunkSize; }

  void append(size_t len) {
    crc = crc32(crc, bytes + received, len);
    received += len;
  }

  bool accept(const uint8_t* p, size_t len, uint32_t token, uint32_t nonce) {
    if (len <= chunkHeader || len > chunkHeader + chunkSize || memcmp(p, "AWA1", 4) ||
        read32(p + 4) != token || memcmp(p + 8, id, idSize) ||
        read32(p + 24) != nonce || p[34] != next()) return false;
    const size_t total = (size_t(p[28]) << 8) | p[29];
    const uint32_t checksum = read32(p + 30);
    if (total < 4 || total > imageLimit || received >= total ||
        (size && (size != total || expectedCrc != checksum))) return false;
    const size_t left = total - received;
    const size_t payload = left < chunkSize ? left : chunkSize;
    if (len != chunkHeader + payload) return false;
    size = total;
    expectedCrc = checksum;
    memcpy(bytes + received, p + chunkHeader, payload);
    append(payload);
    return true;
  }

  bool complete() const { return size && size == received; }

  bool verified() const {
    return complete() && size >= 4 && crc == expectedCrc &&
           bytes[0] == 0xff && bytes[1] == 0xd8 &&
           bytes[size - 2] == 0xff && bytes[size - 1] == 0xd9;
  }
};
}  // namespace artworkUdp
