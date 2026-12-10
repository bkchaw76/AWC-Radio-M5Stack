#pragma once

#include <algorithm>
#include <cstdint>

inline float spectrumDisplayTarget(float level) {
  // The analyzer maps -60 dB to 0 dB onto [0, 1]. Treat the lowest 9.6 dB
  // as the display floor, then expand the contrast between quiet and peaks.
  constexpr float floor = 0.16f;
  const float position = std::max(0.0f, std::min(1.0f, (level - floor) / (1 - floor)));
  return position * position * (3 - 2 * position);
}

struct SpectrumBar {
  float start = 0;
  float target = 0;
  uint32_t started = 0;

  float level(uint32_t now) const {
    const float duration = target >= start ? 42.0f : 180.0f;
    const float progress = std::min(1.0f, (now - started) / duration);
    return start + (target - start) * progress;
  }

  void retarget(float next, uint32_t now) {
    if (next == target) return;
    start = level(now);
    target = next;
    started = now;
  }

  void reset(float value, uint32_t now) {
    start = target = value;
    started = now;
  }
};

struct SpectrumStrip {
  int y;
  int height;
  bool grow;
};

inline SpectrumStrip spectrumChangedStrip(int baseline, int before, int after) {
  return {baseline - std::max(before, after), std::max(before, after) - std::min(before, after),
          after > before};
}
