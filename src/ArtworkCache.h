#pragma once
#include "UdpArtwork.h"
#include <stdio.h>
#include <ff.h>

extern "C" int awcArtSD(bool active);

namespace albumArtwork {
// Owned by the display task. FIL (including its sector buffer), directory
// cursor and eviction candidates live inside the PSRAM Work allocation.
class ArtworkCache {
 public:
  enum class Result { More, Miss, Hit, Saved, Failed };
  static constexpr size_t limit = 12u * 1024 * 1024;

  void cancel() {
    if (!opened && !scanning) return;
    Scope scope;
    closeHandles();
    // A partial temp is never a hit. Truncate on next save instead of
    // issuing an extra metadata write during cancellation or low heap.
  }

  Result lookup(artworkUdp::Assembly& image) {
    Scope scope;
    replaceBad = false;
    evicted = 0;
    if (scope.drive < 0 || scope.drive > 9) return Result::Miss;
    dir[0] = temp[0] = char('0' + scope.drive);
    int pos = snprintf(path, sizeof(path), "%s/u", dir);
    const char hex[] = "0123456789abcdef";
    for (uint8_t b : image.id) {
      path[pos++] = hex[b >> 4];
      path[pos++] = hex[b & 15];
    }
    memcpy(path + pos, ".bin", 5);
    const FRESULT status = f_open(&file, path, FA_READ);
    writable = status == FR_NO_FILE;
    if (status != FR_OK) return Result::Miss;
    opened = true;
    const auto size = f_size(&file);
    if (size < 8 || size > artworkUdp::imageLimit + 4) return miss(true);
    uint8_t header[4];
    UINT n;
    if (f_read(&file, header, 4, &n) != FR_OK || n != 4) return miss(false);
    image.size = size - 4;
    image.expectedCrc = artworkUdp::read32(header);
    return Result::More;
  }

  Result readBlock(artworkUdp::Assembly& image) {
    Scope scope;
    UINT n;
    const UINT count = block(image.size - image.received, image.received);
    if (f_read(&file, image.bytes + image.received, count, &n) != FR_OK ||
        n != count) return miss(false);
    image.append(count);
    if (!image.complete()) return Result::More;
    if (!image.verified()) return miss(true);
    return closeHandles() ? Result::Hit : Result::Miss;
  }

  bool canSave() const { return writable; }
  unsigned evicted = 0;

  bool writingData() const {return step==Step::Data;}
  void start() { step = Step::Prepare; }

  Result save(const artworkUdp::Assembly& image, size_t& saved) {
    Scope scope;
    if (!writable || scope.drive < 0) return fail();
    switch (step) {
      case Step::Prepare:
        // Never unlink a valid destination. FatFs refuses rename over
        // an existing file. Only replace a proven malformed cache entry.
        if (replaceBad) {
          indexed = false;
          if (f_unlink(path) != FR_OK) return fail();
          replaceBad = false;
          return Result::More;
        }
        if (!indexed) return scan();
        if (used + image.size + 4 > limit) {
          if (!victims) {
            indexed = false;
            return Result::More;
          }
          const auto& victim = oldest[--victims];
          if (f_unlink(victim.path) != FR_OK) return fail();
          used -= victim.bytes;
          ++evicted;
          return Result::More;
        }
        if (f_open(&file, temp, FA_WRITE | FA_CREATE_ALWAYS) != FR_OK) return fail();
        opened = true;
        {
          uint8_t header[4];
          artworkUdp::write32(header, image.expectedCrc);
          UINT n;
          if (f_write(&file, header, 4, &n) != FR_OK || n != 4) return fail();
        }
        saved = 0;
        step = Step::Data;
        return Result::More;
      case Step::Data: {
        const UINT count = block(image.size - saved, saved);
        UINT n;
        if (f_write(&file, image.bytes + saved, count, &n) != FR_OK ||
            n != count) return fail();
        saved += n;
        if (saved == image.size) step = Step::Close;
        return Result::More;
      }
      case Step::Close:
        if (!closeHandles()) return fail();
        step = Step::Publish;
        return Result::More;
      case Step::Publish:
        if (f_rename(temp, path) != FR_OK) return fail();
        used += saved + 4;
        return Result::Saved;
    }
    return fail();
  }

 private:
  struct Scope {
    int drive = awcArtSD(true);
    ~Scope() { awcArtSD(false); }
  };
  enum class Step { Prepare, Data, Close, Publish };
  Step step = Step::Prepare;
  FIL file{};
  FF_DIR cursor{};
  FILINFO info{};
  char dir[20] = "0:/station-logos";
  char temp[40] = "0:/station-logos/udp-art40.tmp";
  char path[64]{};
  bool opened = false, scanning = false, writable = false, replaceBad = false;
  bool indexed = false;
  uint64_t used = 0;
  struct Candidate { char path[64]; uint32_t stamp; uint64_t bytes; };
  Candidate oldest[12];
  unsigned victims = 0;

  static UINT block(size_t remaining, size_t offset) {
    // Include the CRC header in the first 4 KiB file boundary.
    const size_t capacity = offset ? 4096 : 4092;
    return UINT(remaining < capacity ? remaining : capacity);
  }

  bool closeHandles() {
    bool ok = true;
    if (opened) ok = f_close(&file) == FR_OK;
    if (scanning) ok = f_closedir(&cursor) == FR_OK && ok;
    opened = scanning = false;
    return ok;
  }
  Result miss(bool bad) {
    writable = replaceBad = closeHandles() && bad;
    return Result::Miss;
  }
  Result fail() {
    indexed = false;
    closeHandles();
    return Result::Failed;
  }

  Result scan() {
    if (!scanning) {
      if (f_opendir(&cursor, dir) != FR_OK) return fail();
      scanning = true;
      victims = 0;
      used = 0;
    }
    // FatFs returns sizes and timestamps without opening each file.
    // Keep only the oldest few entries, newest candidate first.
    const uint32_t startUs = micros();
    for (unsigned i = 0; i < 16 && uint32_t(micros() - startUs) < 4000; ++i) {
      if (f_readdir(&cursor, &info) != FR_OK) return fail();
      const char* name = info.fname;
      if (!*name) {
        if (!closeHandles()) return fail();
        indexed = true;
        return Result::More;
      }
      if ((info.fattrib & AM_DIR) || strlen(name) != 37 || name[0] != 'u' ||
          strspn(name + 1, "0123456789abcdef") != 32 || strcmp(name + 33, ".bin")) continue;
      used += info.fsize;
      const uint32_t stamp = (uint32_t(info.fdate) << 16) | info.ftime;
      if (victims == sizeof(oldest) / sizeof(oldest[0])) {
        if (stamp >= oldest[0].stamp) continue;
        --victims;
        memmove(oldest, oldest + 1, victims * sizeof(Candidate));
      }
      unsigned j = victims++;
      while (j && oldest[j - 1].stamp < stamp) {
        oldest[j] = oldest[j - 1];
        --j;
      }
      auto& entry = oldest[j];
      memcpy(entry.path, dir, sizeof("0:/station-logos") - 1);
      entry.path[sizeof("0:/station-logos") - 1] = '/';
      memcpy(entry.path + sizeof("0:/station-logos"), name, 38);
      entry.stamp = stamp;
      entry.bytes = info.fsize;
    }
    return Result::More;
  }
};
}  // namespace albumArtwork
