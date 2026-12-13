#pragma once

#include <atomic>
#include <stdint.h>

// One writer (M5Unified mixer), one reader (loopTask). Lifetime boundaries
// are serialized by Speaker.end() joining the mixer before another begin.
template<class Handle>
class SpeakerTiming {
 public:
  struct Window {
    Handle mixer;
    int core;
    uint32_t spanMs, blocks, maxGapUs;
  };

  void reset(uint32_t nowMs) {
    mixer_.store(nullptr);
    core_.store(-1);
    blocks_.store(0);
    peak_.store(0);
    since_ = nowMs;
    haveLast_ = false;
  }

  // Callback only. No stack scans, register access, logging or waits.
  void note(uint32_t nowUs, int core, Handle mixer) {
    core_.store(core, std::memory_order_relaxed);
    if (haveLast_) {
      const uint32_t gap = nowUs - last_;
      // Only the mixer raises the peak. The reader only clears it.
      if (gap > peak_.load(std::memory_order_relaxed))
        peak_.store(gap, std::memory_order_relaxed);
    } else {
      haveLast_ = true;
      mixer_.store(mixer, std::memory_order_release);
    }
    last_ = nowUs;
    blocks_.fetch_add(1, std::memory_order_relaxed);
  }

  Window take(uint32_t nowMs) {
    Window w{mixer_.load(std::memory_order_acquire), core_.load(),
             nowMs - since_, blocks_.exchange(0), peak_.exchange(0)};
    since_ = nowMs;
    // Keep the preceding release for a gap straddling a report boundary.
    return w;
  }

 private:
  std::atomic<Handle> mixer_{nullptr};
  std::atomic<int> core_{-1};
  std::atomic<uint32_t> blocks_{0}, peak_{0};
  uint32_t since_ = 0, last_ = 0;
  bool haveLast_ = false;
};

// Original ESP32, standard two-slot I2S. M5Unified programs raw HW v1
// dividers. This is an estimate from register values, not a measured WS.
inline unsigned speakerDividerHz(unsigned n, unsigned a, unsigned b,
                                 unsigned bck, unsigned bits, bool apll) {
  if (apll || !n || !bck || !bits || (b && b >= a)) return 0;
  if (!a) a = 1;
  const uint64_t divisor = uint64_t(n*a+b)*bck*bits;
  return unsigned((80000000ULL*a + divisor/2) / divisor);
}
