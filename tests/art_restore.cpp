#include "ArtworkSelection.h"
#include "ArtworkBudget.h"
#include <cassert>
#include <cstdio>

using albumArtwork::ArtworkSelection;
using Route = ArtworkSelection::Restore;

int main() {
  ArtworkSelection s;
  artworkUdp::Assembly image{};
  const uint8_t first[artworkUdp::idSize] = {1};
  const uint8_t next[artworkUdp::idSize] = {2};
  s.generation = 7;
  strcpy(s.title, "Song");
  strcpy(s.artist, "Artist");
  s.active = true;
  assert(s.resume(image,true) == Route::Offer);
  s.acceptId(image, first);
  image.size = 4;
  image.bytes[0] = 0xff;
  image.bytes[1] = 0xd8;
  image.bytes[2] = 0xff;
  image.bytes[3] = 0xd9;
  image.expectedCrc = artworkUdp::crc32(0,image.bytes,4);
  image.append(2);
  // Interrupted assembly must never be treated as a canvas or JPEG.
  assert(s.resume(image,true) == Route::Cache);
  assert(s.resume(image,false) == Route::Offer);
  image.append(2);
  assert(s.resume(image,true) == Route::Jpeg);
  image.expectedCrc ^= 1;
  assert(s.resume(image,true) == Route::Cache);
  image.expectedCrc ^= 1;
  s.bindCanvas(image);
  albumArtwork::SocketBudget budget;
  budget.selectSong(7,"Song","Artist");
  while (budget.take()) {}
  // Setup, Radio and both output switches change the page, not the song.
  for (int i=0; i<8; ++i) {
    s.hidden = true;
    assert(s.matches(7,"Song","Artist") && s.valid(image));
    assert(s.resume(image,true) == Route::Canvas && !s.hidden);
    assert(budget.opens == albumArtwork::socketLimit);
  }
  assert(budget.observe(100));
  assert(s.resume(image,true) == Route::Canvas && !budget.take());
  // Same text with a different image cannot reuse the old pixels.
  image.id[0] = 2;
  assert(!s.valid(image));
  s.acceptId(image,next);
  assert(!s.decoded && !image.received && !image.size);
  assert(s.resume(image,true) == Route::Cache);
  s.hidden = true;
  assert(!s.matches(8,"Song","Artist"));
  assert(!s.matches(7,"Song","Other"));
  assert(!s.matches(7,"Other","Artist"));
  assert(!s.matches(7,"Station",""));
  assert(!s.matches(7,"",""));
  s.forget(image);
  assert(!s.matches(7,"Song","Artist"));
  assert(!s.hidden && !s.decoded && !artworkUdp::validId(image.id));
  assert(s.resume(image,true) == Route::Offer);
  puts("PASS artwork navigation, identity and cache fallback");
}
