#pragma once
#include <stdint.h>
#include <string.h>

namespace setupUi {
constexpr char firmwareVersion[]="WG.04.10";
enum class Item : uint8_t { Bluetooth, Speaker,
#if AWC_UDP_ARTWORK
  Artwork,
#endif
#ifdef AWC_WG02
  WireGuard,
#endif
  Theme, Power, Network, Link, Version, Count
#if !AWC_UDP_ARTWORK
  , Artwork
#endif
};
constexpr unsigned visibleRows=8;
inline unsigned firstRow(Item i) {
  return unsigned(i)<visibleRows?0:unsigned(i)+1-visibleRows;
}
inline bool info(Item i) { return i >= Item::Power && i < Item::Version; }
inline Item step(Item i, bool back, bool pages) {
  const unsigned first = pages ? unsigned(Item::Power) : 0;
  const unsigned count = unsigned(pages ? Item::Version : Item::Count) - first;
  return Item(first + (unsigned(i)-first + (back ? count-1 : 1)) % count);
}
inline const char* title(Item i) {
  switch(i) {
    case Item::Version: return "Firmware version";
    case Item::Power: return "Power Status";
    case Item::Network: return "Network Status";
    case Item::Link: return "Bluetooth Status";
    default: return "Setup";
  }
}

// The first reading is immediate. Display wakeups or redraw requests cannot
// cause another sample of the same visible page within a second.
struct Cadence {
  Item page = Item::Count;
  uint32_t last = 0;
  bool due(Item next, uint32_t now) {
    const bool changed = page != next;
    page = next;
    if (!info(next) || (!changed && now-last < 1000)) return false;
    last = now;
    return true;
  }
};

// Remember only an actual name from an existing matched discovery result.
// The configured search prefix and last paired address are not live readings.
struct Peer {
  uint8_t named[6] = {}, remote[6] = {};
  char name[64] = {};
  void remember(const uint8_t* address, const char* text) {
    memcpy(named,address,6);
    size_t n = 0;
    while (n < sizeof(name)-1 && text[n]) ++n;
    while (n && (uint8_t(text[n]) & 0xc0) == 0x80) --n;
    memcpy(name,text,n);
    name[n] = 0;
  }
  void connection(const uint8_t* address) {
    if (address) memcpy(remote,address,6);
    else memset(remote,0,6);
  }
  bool known() const {
    const uint8_t empty[6] = {};
    return memcmp(remote,empty,6) != 0;
  }
  const char* label() const {
    return known() && name[0] && !memcmp(remote,named,6) ? name : "N/A";
  }
};
inline unsigned bars(int dbm) {
  return dbm >= -55 ? 4 : dbm >= -67 ? 3 : dbm >= -78 ? 2 : 1;
}
} // namespace setupUi
