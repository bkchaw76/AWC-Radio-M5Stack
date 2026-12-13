#pragma once
#include <stddef.h>
#include <stdint.h>

namespace logoPng {
inline uint32_t word(const uint8_t* p) {
  return (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) | (uint32_t(p[2]) << 8) | p[3];
}

// Called on a decoded PNG. Only inspect chunk headers before IDAT and
// palette opacity bytes. The server can emit a fully opaque tRNS table.
inline bool usesBackground(const uint8_t* data, size_t size) {
  if (size < 33) return true;
  const uint8_t type = data[25];
  if (type == 4 || type == 6) return true;
  for (size_t pos = 33; size - pos >= 12;) {
    const uint32_t n = word(data + pos);
    if (n > size - pos - 12) return true;
    const uint32_t tag = word(data + pos + 4);
    if (tag == 0x49444154) return false; // IDAT
    if (tag == 0x74524e53) { // tRNS
      if (type != 3 || n > 256) return true;
      for (size_t i = 0; i < n; ++i)
        if (data[pos + 8 + i] != 255) return true;
      return false;
    }
    pos += 12 + n;
  }
  return true;
}

struct Composition {
  bool valid = false;
  bool transparent = false;
  uint16_t background = 0;

  bool matches(uint16_t bg) const {
    return valid && (!transparent || background == bg);
  }

  void decoded(const uint8_t* png, size_t size, uint16_t bg, bool singapore) {
    // Opaque GTA logos may still declare unused transparent palette slots.
    transparent = singapore && usesBackground(png, size);
    background = bg;
    valid = true;
  }
};
} // namespace logoPng
