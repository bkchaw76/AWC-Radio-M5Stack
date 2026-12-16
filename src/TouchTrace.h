#pragma once

#include <stdint.h>
#include <string.h>
#include "PeriodicReport.h"

// loopTask only. Observe the cached M5.update() snapshot, never read the
// controller or feed state back into button handling. A gesture is the
// contiguous set of polls with at least one live contact.
class TouchTrace {
  struct Point {
    int16_t x, y;
    uint8_t id;
  };
  struct Gesture {
    uint32_t start, elapsed, samples, minGap, maxGap;
    Point first, last;
    int16_t minX, maxX, minY, maxY;
    uint8_t ids, peak, down, seen, clicks, holds, releases;
    char actions[32];
  };
  static constexpr unsigned capacity = 4;
  Gesture live{}, pending[capacity]{};
  unsigned head = 0, count = 0, dropped = 0;
  bool ending = false;

  static const char* buttons(unsigned mask) {
    static const char* const names[] = {"-","A","B","AB","C","AC","BC","ABC"};
    return names[mask];
  }

 public:
  unsigned lostReports() const {return dropped;}
  template<class Device>
  void sample(uint32_t now, Device& device) {
    auto& touch = device.Touch;
    const unsigned entries = touch.getCount();
    if (!entries && !live.samples) return;
    unsigned points = 0, ids = 0;
    for (unsigned i = 0; i < entries; ++i) {
      const auto& raw = touch.getTouchPointRaw(i);
      // getCount() can include release details and stale duplicate slots.
      if (raw.id >= touch.TOUCH_MAX_POINTS || !touch.getDetail(i).isPressed() || (ids & (1u << raw.id))) continue;
      ids |= 1u << raw.id;
      Point p{int16_t(raw.x), int16_t(raw.y), uint8_t(raw.id)};
      if (!live.samples && !points) {
        live = Gesture{};
        live.start = now;
        live.minGap = UINT32_MAX;
        live.first = p;
        live.minX = live.maxX = p.x;
        live.minY = live.maxY = p.y;
      }
      // Prefer the original ID if contact order changes. Bounds cover all IDs.
      if (!points || p.id == live.first.id) live.last = p;
      if (p.x < live.minX) live.minX = p.x;
      if (p.x > live.maxX) live.maxX = p.x;
      if (p.y < live.minY) live.minY = p.y;
      if (p.y > live.maxY) live.maxY = p.y;
      ++points;
    }
    if (!points && !live.samples) return;
    if (live.samples) {
      // Include the release poll. Unsigned differences handle millis() wrap.
      const uint32_t elapsed = now - live.start;
      const uint32_t gap = elapsed - live.elapsed;
      live.elapsed = elapsed;
      if (gap < live.minGap) live.minGap = gap;
      if (gap > live.maxGap) live.maxGap = gap;
    }
    if (points > live.peak) live.peak = points;
    live.ids |= ids;
    auto& a = device.BtnA;
    auto& b = device.BtnB;
    auto& c = device.BtnC;
    const unsigned pressed = a.isPressed() | (b.isPressed()<<1) | (c.isPressed()<<2);
    if (!live.samples) live.down = pressed;
    live.seen |= pressed;
    live.clicks |= a.wasClicked() | (b.wasClicked()<<1) | (c.wasClicked()<<2);
    live.holds |= a.wasHold() | (b.wasHold()<<1) | (c.wasHold()<<2);
    live.releases |= a.wasReleased() | (b.wasReleased()<<1) | (c.wasReleased()<<2);
    ending = !points;
    if (points) ++live.samples;
  }

  // Only called from the branch that actually won dispatch. Bound long holds.
  void action(const char* name) {
    if (!live.samples) return;
    char* s = live.actions;
    const size_t used = strlen(s), len = strlen(name);
    if (used && s[used-1] == '~') return;
    // Collapse repeated volume steps, keeping space for a stray release action.
    if (used >= len && (used == len || s[used-len-1] == ',') &&
        !memcmp(s + used - len, name, len)) return;
    if (used + len + 2 >= sizeof(live.actions)) {
      s[used] = '~';
      return;
    }
    if (used) s[used] = ',';
    memcpy(s + used + (used != 0), name, len + 1);
  }

  // Called after dispatch, including early returns on release.
  void finishPoll() {
    if (!ending) return;
    ending = false;
    if (count == capacity) ++dropped;
    else {
      pending[(head + count) % capacity] = live;
      ++count;
    }
    live.samples = 0;
  }

  void publish(PeriodicReport& report) {
    if (!count || !report.idle()) return;
    const auto& g = pending[head];
    report.printf("[TOUCH] t=%u ms=%u n=%u dt=%u/%u id=%u>%u ids=%x peak=%u "
                  "xy=%d,%d>%d,%d x=%d..%d y=%d..%d down=%s seen=%s click=%s hold=%s up=%s act=%s drop=%u\n",
                  unsigned(g.start), unsigned(g.elapsed), unsigned(g.samples),
                  unsigned(g.minGap), unsigned(g.maxGap), unsigned(g.first.id),
                  unsigned(g.last.id), unsigned(g.ids), unsigned(g.peak),
                  int(g.first.x), int(g.first.y), int(g.last.x), int(g.last.y),
                  int(g.minX), int(g.maxX), int(g.minY), int(g.maxY),
                  buttons(g.down), buttons(g.seen), buttons(g.clicks), buttons(g.holds),
                  buttons(g.releases), g.actions[0] ? g.actions : "-", dropped);
    if (report.publishEvent()) dropped = 0;
    else ++dropped;
    head = (head + 1) % capacity;
    --count;
  }
};
