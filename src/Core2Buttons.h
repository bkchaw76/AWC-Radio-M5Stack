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
    unsigned ids = 0, liveCount = 0, first = 0;
    bool ownerInStrip = false;
    const unsigned entries = Touch.getCount();
    for (unsigned i = 0; i < entries; ++i) {
      const auto& raw = Touch.getTouchPointRaw(i);
      // Release details and duplicate slots can still be in the cache.
      if (raw.id >= Touch.TOUCH_MAX_POINTS || !Touch.getDetail(i).isPressed() ||
          (ids & (1u << raw.id))) continue;
      ids |= 1u << raw.id;
      if (!liveCount) first = i;
      ++liveCount;
      if (owner != None && raw.id == ownerId && inStrip(raw.y)) ownerInStrip = true;
    }

    // Decide only after inspecting every live ID, including off-strip contacts.
    // A rejected start or lost owner stays blocked until a clear poll.
    if (!occupied && liveCount == 1) {
      const auto& raw = Touch.getTouchPointRaw(first);
      if (inStrip(raw.y) && raw.x >= 0 && raw.x <= 319) {
        ownerId = raw.id;
        owner = raw.x < 95 ? Left : raw.x < 240 ? Middle : Right;
      }
    } else if (!ownerInStrip) {
      owner = None;
    }
    occupied = liveCount != 0;

    BtnA.setRawState(buttonTime, owner == Left);
    BtnB.setRawState(buttonTime, owner == Middle);
    BtnC.setRawState(buttonTime, owner == Right);
    // Arm only on the accepted press edge. Owner loss stops repeats even
    // if M5Unified is still debouncing the corresponding release.
    if (owner != Left && owner != Right) {
      stepDelay = 0;
    } else if ((owner == Left ? BtnA : BtnC).wasPressed()) {
      stepFrom = pollTime;
      stepDelay = 500;
    }
  }

  // Preserve .53's poll-start clock, 500 ms hold and 200 ms repeat.
  // Called only outside Setup. Return the original volume button numbers.
  int volumeStep(uint32_t now) {
    if (!stepDelay || now - stepFrom < stepDelay) return 0;
    stepFrom = now;
    stepDelay = 200;
    return owner == Left ? 1 : 3;
  }

 private:
  static bool inStrip(int y) { return y >= 240 && y <= 279; }
  enum Key : uint8_t { None, Left, Middle, Right };
  Key owner = None;
  uint16_t ownerId = 0;
  bool occupied = false;
  uint32_t stepFrom = 0;
  uint16_t stepDelay = 0; // zero means disarmed
};
