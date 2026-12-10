#include "MetadataUdpPacket.h"

#include <cassert>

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
}
