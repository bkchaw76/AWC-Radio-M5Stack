#include "LogoComposition.h"
#include <cassert>
#include <cstdio>
#include <cstring>

int main() {
  // Model the server's indexed PNG header and transparency table.
  // These tests exercise the chunk scan after normal PNG validation.
  uint8_t png[73] = {};
  png[25] = 3;
  png[36] = 3;
  std::memcpy(png+37,"PLTE",4);
  png[51] = 1;
  std::memcpy(png+52,"tRNS",4);
  std::memcpy(png+65,"IDAT",4);
  logoPng::Composition state;
  constexpr uint16_t black=0, white=0xffff;
  assert(!state.matches(black));
  png[56] = 255;
  state.decoded(png,sizeof png,black,true);
  assert(state.matches(black) && state.matches(white));
  png[56] = 0; // Unused transparent entry in an opaque GTA palette.
  state.decoded(png,sizeof png,black,false);
  assert(state.matches(white));
  png[56] = 128;
  state.decoded(png,sizeof png,black,true);
  assert(state.matches(black) && !state.matches(white));
  unsigned reads=0;
  auto paint = [&](uint16_t bg, bool setup, bool album, bool cache) {
    if (setup || album || state.matches(bg)) return;
    ++reads;
    if (cache) state.decoded(png,sizeof png,bg,true);
  };
  for (int i=0; i<20; ++i) paint(i%2 ? black : white,true,false,true);
  paint(black,false,false,true);
  paint(white,false,true,true);
  assert(!reads);
  paint(white,false,false,false);
  assert(reads==1 && state.matches(black) && !state.matches(white));
  paint(white,false,false,true);
  for (int i=0; i<100; ++i) paint(white,false,false,true);
  assert(reads==2 && state.matches(white));
  paint(black,false,false,true);
  assert(reads==3 && state.matches(black));
  png[56]=0;
  assert(logoPng::usesBackground(png,sizeof png));
  png[25]=2; // RGB colour key
  assert(logoPng::usesBackground(png,sizeof png));
  std::memcpy(png+52,"IDAT",4);
  assert(!logoPng::usesBackground(png,sizeof png));
  png[25]=6;
  assert(logoPng::usesBackground(png,sizeof png));
  png[25]=3;
  png[33]=255;
  assert(logoPng::usesBackground(png,sizeof png));
  assert(logoPng::usesBackground(png,20));
  std::puts("PASS logo transparency, navigation and cache reuse");
}
