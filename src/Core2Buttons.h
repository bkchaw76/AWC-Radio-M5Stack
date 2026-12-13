#pragma once
#include <stdint.h>
#include <utility/Button_Class.hpp>

// Application-only adapter. M5.update() remains the sole touch poll.
// Expose the cached contacts and mapped keys together for the .53 trace.
template<class TouchCache>
class Core2Buttons {
 public:
  const TouchCache& Touch;
  m5::Button_Class BtnA, BtnB, BtnC;

  explicit Core2Buttons(const TouchCache& touch) : Touch(touch) {}

  void update(uint32_t buttonTime, uint32_t pollTime) {
    unsigned ids = 0;
    Key initial = None;
    bool ownerInStrip = false;
    const unsigned entries = Touch.getCount();
    for (unsigned i = 0; i < entries; ++i) {
      const auto& raw = Touch.getTouchPointRaw(i);
      // Release details and duplicate slots can still be in the cache.
      if (raw.id >= Touch.TOUCH_MAX_POINTS || !Touch.getDetail(i).isPressed() ||
          (ids & (1u << raw.id))) continue;
      const bool strip = raw.y >= 240 && raw.y <= 279;
      if (!occupied) {
        // No unambiguous first contact if two fingers arrive together.
        if (!ids && strip && raw.x >= 0 && raw.x <= 319) {
          ownerId = raw.id;
          initial = raw.x < 95 ? Left : raw.x < 240 ? Middle : Right;
        } else {
          initial = None;
        }
      } else if (raw.id == ownerId && strip) {
        ownerInStrip = true;
      }
      ids |= 1u << raw.id;
    }

    // Never transfer a press on X drift, contact reorder or another finger.
    // Strip exit releases the key. Rearm only after all contacts have lifted.
    if (!occupied) owner = initial;
    else if (!ownerInStrip) owner = None;
    occupied = ids != 0;

    BtnA.setRawState(buttonTime, owner == Left);
    BtnB.setRawState(buttonTime, owner == Middle);
    BtnC.setRawState(buttonTime, owner == Right);
    if (BtnA.wasPressed() || BtnC.wasPressed()) holdStart = lastStep = pollTime;
  }

  // Preserve .53's poll-start clock, 500 ms hold and 200 ms repeat.
  // Called only outside Setup. Return the original volume button numbers.
  int volumeStep(uint32_t now) {
    const int button = BtnA.isPressed() ? 1 : BtnC.isPressed() ? 3 : 0;
    if (!button || now - holdStart < 500 || now - lastStep < 200) return 0;
    lastStep = now;
    return button;
  }

 private:
  enum Key : uint8_t { None, Left, Middle, Right };
  Key owner = None;
  uint16_t ownerId = 0;
  bool occupied = false;
  uint32_t holdStart = 0, lastStep = 0;
};
