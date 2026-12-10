#include "MetadataUdpPacket.h"
#include "UdpArtwork.h"

#include <cassert>

void testArtwork() {
  using namespace udpArtwork;
  const uint8_t known[] = "123456789";
  assert(crc32(0, known, sizeof(known) - 1) == 0xcbf43926u);
  Image image{};
  uint8_t id[idSize] = {1, 2, 3};
  image.reset(id, 4);
  uint8_t expected[chunkSize * 2 + 7];
  for (unsigned i = 0; i < sizeof(expected); ++i) expected[i] = uint8_t(i ^ (i >> 8));
  const uint32_t crc = crc32(0, expected, sizeof(expected));
  uint8_t chunk[udpArtwork::packetLimit]{};
  memcpy(chunk, "AWA1", 4);
  metadataUdp::write32(chunk + 4, 10);
  memcpy(chunk + 8, id, sizeof(id));
  metadataUdp::write32(chunk + 24, 4);
  chunk[28] = sizeof(expected) >> 8;
  chunk[29] = uint8_t(sizeof(expected));
  metadataUdp::write32(chunk + 30, crc);
  auto prepare = [&](unsigned index, size_t size) {
    chunk[34] = index;
    memcpy(chunk + udpArtwork::headerSize, expected + index * chunkSize, size);
    return udpArtwork::headerSize + size;
  };
  const size_t last = prepare(2, 7);
  assert(!image.accept(chunk, last - 1, 10));
  assert(!image.accept(chunk, last, 9));  // Old station token.
  chunk[8] = 8;
  assert(!image.accept(chunk, last, 10));
  chunk[8] = id[0];
  chunk[28] = 97;
  assert(!image.accept(chunk, last, 10));  // Image exceeds 24 KiB.
  chunk[28] = sizeof(expected) >> 8;
  assert(image.accept(chunk, last, 10));  // Final chunk arrives first.
  assert(!image.accept(chunk, last, 10));  // Duplicate.
  assert(image.missing() == 0);
  assert(image.accept(chunk, prepare(0, chunkSize), 10));
  assert(image.missing() == 1);
  assert(image.accept(chunk, prepare(1, chunkSize), 10));  // Retransmitted gap.
  assert(image.missing() == maxChunks);
  assert(!memcmp(image.bytes, expected, sizeof(expected)));
  assert(crc32(crc32(0, image.bytes, chunkSize), image.bytes + chunkSize, image.size - chunkSize) == image.crc);
  image.bytes[chunkSize] ^= 1;
  assert(crc32(0, image.bytes, image.size) != image.crc);
  image.reset(id, 5);
  assert(!image.accept(chunk, prepare(1, chunkSize), 10));  // Old song transfer.
}

int main() {
  using namespace metadataUdp;
  uint8_t bytes[] = {'A', 'W', 'M', '1', 0, 0, 0, 0, 0, 0, 0, 0,
                     0, 7, 0, 0, 'D', 'J', ' ', 0xe9, 0x9f, 0xb3, '!'};
  write32(bytes + 4, 0x5b128977u);
  write32(bytes + 8, 0xffffffffu);
  Packet packet{};
  assert(decode(bytes, sizeof(bytes), packet));
  assert(packet.token == 0x5b128977u && packet.sequence == 0xffffffffu);
  assert(packet.titleSize == 7 && packet.artistSize == 0);
  assert(memcmp(packet.title, bytes + headerSize, 7) == 0);
  assert(newer(0, packet.sequence) && !newer(packet.sequence, 0));
  assert(!newer(7, 7) && !newer(6, 7) && newer(8, 7));
  assert(!decode(bytes, sizeof(bytes) - 1, packet));
  bytes[14] = 2;
  assert(!decode(bytes, sizeof(bytes), packet));
  bytes[14] = 0;
  bytes[headerSize] = 0;
  assert(!decode(bytes, sizeof(bytes), packet));
  uint8_t extended[extendedHeaderSize + 1] = {};
  memcpy(extended, "AWM2", 4);
  extended[13] = 1;
  extended[headerSize] = 7;
  write32(extended + headerSize + artworkIdSize, 15);
  extended[extendedHeaderSize] = 'A';
  assert(decode(extended, sizeof(extended), packet));
  assert(packet.artwork[0] == 7 && packet.track == 15 && packet.title[0] == 'A');
  testArtwork();
}
