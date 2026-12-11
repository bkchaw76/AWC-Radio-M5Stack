#pragma once
#include <stdint.h>

namespace albumArtwork {
// Four consecutive healthy samples over >=600 ms. A stale observation
// never counts as continuous headroom, including across display stalls.
struct Budget {
  uint32_t sampled = 0, priorMin = 0;
  unsigned good = 0;
  bool seen = false;

  void reset() { good = 0; seen = false; }

  bool ready(uint32_t now, unsigned heap, unsigned largest, unsigned low) {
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
