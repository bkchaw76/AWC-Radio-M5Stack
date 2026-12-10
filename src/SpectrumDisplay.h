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

inline float spectrumDisplayResponse(float previous, float target, uint32_t elapsedMs) {
  if (target >= previous) return target;
  // Let quiet passages clear quickly while retaining a short decay at higher levels.
  const float releaseMs = 240.0f + 100.0f * target;
  const float fall = std::min<uint32_t>(elapsedMs, 160) / releaseMs;
  return std::max(target, previous - fall);
}
