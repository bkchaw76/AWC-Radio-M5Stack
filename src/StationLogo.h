#pragma once

#include <atomic>
#include <M5Unified.h>

#include "LogoComposition.h"

// One display-worker-owned sprite. Only load() may use a network grant.
class StationLogo {
 public:
  bool load(const char* streamUrl, const std::atomic<unsigned>& selection, unsigned station,
            bool singapore, bool localOnly=false, uint8_t* scratch=nullptr);
  // The display owner supplies permanent PSRAM for the two optional preview slots.
  void bindPreview(uint16_t* pixels);
  static uint64_t assetStamp(const char* streamUrl);
  // Display-owner observations only. No file handles or second decode.
  const char* failure=nullptr;
  unsigned sdUs=0,pngUs=0;
  const char* expectedPath() const { return path; }
  M5Canvas* image();   // Lazy SD-only restoration when a logo is actually painted.
  M5Canvas* current(); // Overlay lookup never initiates I/O.

 private:
  M5Canvas canvas{&M5.Display};
  char path[sizeof("/station-logos") + 64 + sizeof(".png")] = {};
  logoPng::Composition composition;
};
void showStationLogo(M5Canvas& canvas);

// The display task owns SD and LCD. Close each file before touching the LCD.
bool displayCacheReady();
bool writeDisplayRecord(const char* path,unsigned offset,const uint8_t* bytes,size_t length);
size_t readDisplayCache(const char* path, uint8_t* data, size_t capacity);
bool saveDisplayCache(const char* path, const char* temporary,
                      const uint8_t* data, size_t size);
