#include "ArtworkCache.h"
using albumArtwork::ArtworkCache;
using R = ArtworkCache::Result;
int main() {
  const std::string dir = "1:/station-logos/";
  const auto key = dir + "u00000000000000000000000000000000.bin";
  const auto logo = dir + "logo.png";
  files[logo] = Data(5000);
  for (int i = 1; i <= 512; ++i) {
    char name[40];
    snprintf(name, sizeof name, "u%032x.bin", unsigned(i));
    files[dir + name] = Data(24576);
  }
  ArtworkCache cache;
  artworkUdp::Assembly image{};
  assert(cache.lookup(image) == R::Miss);
  image.size = sizeof(image.bytes);
  image.bytes[0] = image.bytes[image.size-2] = 255;
  image.bytes[1] = 216;
  image.bytes[image.size-1] = 217;
  image.append(image.size);
  image.expectedCrc = image.crc;
  size_t saved = 0;
  auto save = [&]() {
    cache.start();
    for (int i = 0; i < 100; ++i) {
      const auto r = cache.save(image, saved);
      if (r != R::More) return r;
      assert(!files.count(key));
    }
    return R::Failed;
  };
  assert(save() == R::Saved && cache.evicted == 2 && files.count(logo));
  assert(opens == 1 && closes == 1 && files.at(key).size() == image.size + 4);
  auto read = [&]() {
    image.received = image.crc = 0;
    assert(cache.lookup(image) == R::More);
    R result;
    do { result = cache.readBlock(image); } while (result == R::More);
    return result;
  };
  assert(read() == R::Hit);
  files.at(key)[0] ^= 1;
  assert(read() == R::Miss && cache.canSave());
  image.expectedCrc = image.crc;
  shortWrite = 1;
  assert(save() == R::Failed && !files.count(key));
  shortWrite = 0;
  cache.start();
  while (opens == closes) assert(cache.save(image, saved) == R::More);
  cache.cancel();
  assert(!files.count(key) && opens == closes && !active);
  assert(save() == R::Saved && read() == R::Hit);
}
