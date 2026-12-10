#pragma once

#include <atomic>
#include <M5Unified.h>

bool loadStationLogo(M5Canvas& canvas, const char* streamUrl,
                     const std::atomic<unsigned>& selection, unsigned station);
void showStationLogo(M5Canvas& canvas);

// The display task owns SD and LCD. Close each file before touching the LCD.
bool displayCacheReady();
size_t readDisplayCache(const char* path, uint8_t* data, size_t capacity);
bool saveDisplayCache(const char* path, const char* temporary,
                      const uint8_t* data, size_t size);
