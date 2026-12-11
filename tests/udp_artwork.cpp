#include "UdpArtwork.h"
#include <assert.h>
#include "ArtworkBudget.h"

using namespace artworkUdp;

int main() {
  albumArtwork::Budget budget;
  const uint32_t start = 0xffffff00u;
  for (unsigned i = 0; i < 3; ++i)
    assert(!budget.ready(start + i * 200, 11200, 5000, 2992));
  assert(budget.ready(start + 600, 11200, 5000, 2992));
  assert(!budget.ready(start + 800, 11200, 5000, 1500));
  for (unsigned i = 1; i <= 4; ++i)
    assert(budget.ready(start + 800 + i * 200, 11200, 5000, 1500) == (i == 4));
  assert(!budget.ready(start + 1800, 10239, 5000, 1500));
  assert(!budget.ready(start + 2000, 11200, 4095, 1500));
  assert(!budget.ready(start + 2200, 11200, 5000, 1500));
  assert(!budget.ready(start + 2210, 11200, 5000, 1500));
  assert(!budget.ready(start + 2400, 11200, 5000, 1500));
  assert(!budget.ready(start + 2600, 11200, 5000, 1500));
  assert(!budget.ready(start + 3200, 11200, 5000, 1500));
  budget.reset();
  assert(!budget.ready(start + 3400, 11200, 5000, 1500));

  for (unsigned i = 0; i < 8; ++i)
    assert(!budget.ready(start + 3600 + i * 200, 11200, 5000, 140));

  albumArtwork::SocketBudget sockets;
  assert(!sockets.observe(1024));
  sockets.selectSong(1, "Song", "Artist");
  assert(sockets.take() && sockets.take());
  sockets.selectSong(1, "Song", "Artist");  // Same selection after reopening Setup
  assert(sockets.take() && !sockets.take());
  sockets.selectSong(1, "Song", "Artist");
  assert(!sockets.take());
  sockets.selectSong(1, "Song", "Other");
  assert(sockets.take() && sockets.opens == 1);
  sockets.selectSong(2, "Song", "Other");
  assert(sockets.take() && sockets.opens == 1);
  assert(sockets.observe(1023) && !sockets.take());
  sockets.selectSong(3, "New", "Artist");
  assert(sockets.observe(12000) && !sockets.take());
  albumArtwork::SocketBudget previous;
  assert(previous.observe(356) && !previous.take());
  albumArtwork::SocketBudget cold;
  assert(cold.observe(140) && !cold.take());

  assert(newer(1, 0xffffffffu) && !newer(2, 2) && !newer(8, 9));
  const uint8_t blank[idSize] = {};
  uint8_t id[idSize] = {42};
  assert(!validId(blank) && validId(id));

  uint8_t offer[offerHeader + 6] = {'A','W','M','2'};
  write32(offer + 4, 21);
  write32(offer + 8, 11);
  memcpy(offer + 16, id, idSize);
  offer[13] = 4;
  offer[15] = 2;
  memcpy(offer + offerHeader, "SongAB", 6);
  Offer a{};
  assert(decodeOffer(offer, sizeof(offer), 21, a));
  assert(a.sequence == 11 && !memcmp(a.id, id, idSize));
  assert(sameText(a.title, a.titleSize, "Song", false));
  assert(!sameText(a.title, a.titleSize, "Next", true));
  assert(sameText(a.artist, a.artistSize, "AB", true));
  assert(!decodeOffer(offer, sizeof(offer) - 1, 21, a));
  assert(!decodeOffer(offer, sizeof(offer), 22, a));
  offer[offerHeader] = 0;
  assert(!decodeOffer(offer, sizeof(offer), 21, a));

  uint8_t longTitle[116];
  memset(longTitle, 'x', sizeof(longTitle));
  memcpy(longTitle + 111, "\xe6\x99\x9a", 3);
  char clipped[112];
  memset(clipped, 'x', 111);
  clipped[111] = 0;
  assert(sameText(longTitle, sizeof(longTitle), clipped, true));
  assert(!sameText(longTitle, sizeof(longTitle), clipped, false));

  uint8_t jpeg[1028] = {0xff, 0xd8};
  jpeg[1026] = 0xff;
  jpeg[1027] = 0xd9;
  uint8_t packet[packetLimit + 1] = {'A','W','A','1'};
  write32(packet + 4, 21);
  memcpy(packet + 8, id, idSize);
  write32(packet + 24, 42);
  packet[28] = uint8_t(sizeof(jpeg) >> 8);
  packet[29] = uint8_t(sizeof(jpeg));
  const uint32_t crc = crc32(0, jpeg, sizeof(jpeg));
  write32(packet + 30, crc);
  memcpy(packet + chunkHeader, jpeg, chunkSize);

  Assembly image{};
  image.begin(id);
  packet[34] = 1;
  assert(!image.accept(packet, packetLimit, 21, 42));
  packet[34] = 0;
  assert(!image.accept(packet, packetLimit, 20, 42));
  assert(!image.accept(packet, packetLimit, 21, 43));
  assert(!image.accept(packet, packetLimit + 1, 21, 42));
  packet[8] ^= 1;
  assert(!image.accept(packet, packetLimit, 21, 42));
  packet[8] ^= 1;
  assert(image.accept(packet, packetLimit, 21, 42));
  assert(!image.complete() && image.next() == 1);
  assert(!image.accept(packet, packetLimit, 21, 42));

  packet[34] = 1;
  memcpy(packet + chunkHeader, jpeg + chunkSize, 4);
  packet[29] ^= 1;
  assert(!image.accept(packet, chunkHeader + 4, 21, 42));
  packet[29] ^= 1;
  write32(packet + 30, crc ^ 1);
  assert(!image.accept(packet, chunkHeader + 4, 21, 42));
  write32(packet + 30, crc);
  assert(image.accept(packet, chunkHeader + 4, 21, 42));
  assert(image.verified());
  image.bytes[image.size - 1] = 0;
  assert(!image.verified());
  image.bytes[image.size - 1] = 0xd9;
  image.expectedCrc ^= 1;
  assert(!image.verified());
}
