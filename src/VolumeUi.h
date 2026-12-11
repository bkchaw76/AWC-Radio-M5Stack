#pragma once

#include <stdint.h>

namespace volumeUi {
constexpr unsigned maxLevel = 100;
constexpr unsigned hidden = 127;
constexpr uint32_t inactivityMs = 1500;

inline unsigned restoredLevel(unsigned stored) {
  return stored <= maxLevel ? stored : maxLevel;
}

// Publish the setting and its timestamp together between the audio and LCD
// tasks. The display task clears expired notices, including across clock wrap.
inline uint32_t notice(unsigned level, uint32_t now) {
  return (now << 7) | level;
}

inline unsigned levelOf(uint32_t state) {
  return state & 127u;
}

inline uint32_t timeLeft(uint32_t state, uint32_t now) {
  if (state == hidden) return 0;
  const uint32_t elapsed = ((now << 7) - (state & ~127u)) >> 7;
  return elapsed < inactivityMs ? inactivityMs - elapsed : 0;
}

inline int filledWidth(int width, unsigned level) {
  return (width * int(level) + 50) / int(maxLevel);
}

inline bool lightSurface(uint16_t rgb565) {
  const unsigned red = ((rgb565 >> 11) & 31) * 255 / 31;
  const unsigned green = ((rgb565 >> 5) & 63) * 255 / 63;
  const unsigned blue = (rgb565 & 31) * 255 / 31;
  return 299u * red + 587u * green + 114u * blue >= 128000u;
}

struct Preference {
  unsigned saved = maxLevel;
  uint32_t since = 0;
  uint32_t delayMs = inactivityMs;

  void adjusted(uint32_t now) {
    since = now;
    delayMs = inactivityMs;
  }

  bool due(unsigned level, uint32_t now, bool held) const {
    return level != saved && !held && now - since >= delayMs;
  }

  void finished(unsigned level, uint32_t now, bool success) {
    if (success) {
      saved = level;
    } else {
      since = now;
      delayMs = 5000;
    }
  }
};
}  // namespace volumeUi
