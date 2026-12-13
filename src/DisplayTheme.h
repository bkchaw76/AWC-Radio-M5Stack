#pragma once
#include "VolumeUi.h"

namespace displayTheme {
struct Palette {
  uint16_t bg, fg, secondary, accent, track, surface, border, panel, disc, spectrum;
};

constexpr Palette dark  = {0x0000,0xffff,0xd69a,0x7dff,0x424a,0x1905,0x8410,0x2128,0x045f,0x045f};
constexpr Palette light = {0xffff,0x0000,0x4208,0x0295,0xce59,0xffdf,0x738e,0xe73c,0x0295,0x045f};

// Only the LCD owner changes this snapshot, never partway through a paint.
inline Palette& colors() {
  static Palette current = dark;
  return current;
}
inline bool apply(bool useLight) {
  const auto& next = useLight ? light : dark;
  if (colors().bg == next.bg) return false;
  colors() = next;
  return true;
}
inline const char* label() {
  return colors().bg == light.bg ? "Display Theme   Light" : "Display Theme   Dark";
}

struct Preference {
  volumeUi::Preference write;
  bool selected = false;

  void restore(unsigned value) {
    selected = value == 1;
    write.saved = selected;
  }
  void toggle(uint32_t now) {
    selected = !selected;
    write.adjusted(now);
  }
  bool due(uint32_t now, bool held) const {
    return write.due(selected, now, held);
  }
  void finished(uint32_t now, bool ok) {
    write.finished(selected, now, ok);
  }
};
} // namespace displayTheme
