#pragma once
#include <stdint.h>

namespace albumArtwork {
constexpr unsigned criticalHeap = 1024;
constexpr unsigned socketLimit = 3;  // First attempt plus two retries.

// Owned by the display client, independent of the optional PSRAM workspace.
// The key only limits retries. Packet acceptance still compares the full text.
struct SocketBudget {
  uint32_t generation = 0, key = 0;
  unsigned opens = 0;
  bool stopped = false;

  bool observe(unsigned low) {
    if (low < criticalHeap) stopped = true;
    return stopped;
  }

  void selectSong(uint32_t nextGeneration, const char* title, const char* artist) {
    uint32_t hash = 2166136261u;
    for (unsigned field = 0; field < 2; ++field) {
      const char* p = field ? artist : title;
      do { hash = (hash ^ uint8_t(*p)) * 16777619u; } while (*p++);
    }
    if (generation != nextGeneration || key != hash) opens = 0;
    generation = nextGeneration;
    key = hash;
  }

  bool take() {
    if (stopped || opens >= socketLimit) return false;
    ++opens;
    return true;
  }
};

// Four consecutive healthy samples over >=600 ms. A stale observation
// never counts as continuous headroom, including across display stalls.
struct Budget {
  uint32_t sampled = 0, priorMin = 0;
  unsigned good = 0;
  bool seen = false;

  void reset() { good = 0; seen = false; }

  bool ready(uint32_t now, unsigned heap, unsigned largest, unsigned low) {
    if (low < criticalHeap) {
      reset();
      return false;
    }
    const uint32_t gap = now - sampled;
    if (!seen || gap > 500 || low < priorMin || heap < 10240 || largest < 4096)
      good = 0;
    if (seen && gap < 200) return false;
    const bool dipped = seen && low < priorMin;
    sampled = now;
    priorMin = low;
    seen = true;
    if (!dipped && heap >= 10240 && largest >= 4096 && good < 4) ++good;
    return good == 4;
  }
};
}  // namespace albumArtwork
