#include "SpeakerTiming.h"
#include <cassert>
#include <cstdio>

int main() {
  SpeakerTiming<int*> timing;
  int tasks[2] = {};
  // Model speaker entry, mixer restart on flush, and return to Bluetooth.
  // Vary the observed CPU to catch a diagnostic hardcoded to the requested CPU.
  for (unsigned cycle = 0; cycle < 20; ++cycle) {
    for (int pass = 0; pass < 2; ++pass) {
      const uint32_t start = cycle * 20000u + pass * 9000u;
      timing.reset(start);
      auto w = timing.take(start + 1);
      assert(!w.mixer && w.core == -1 && !w.blocks && !w.maxGapUs);
      const int cpu = (cycle + pass) % 2;
      int* task = &tasks[pass];
      uint32_t us = (start + 1) * 1000;
      for (unsigned i = 0; i < 431; ++i) {
        timing.note(us, cpu, task);
        us += 11610;
      }
      w = timing.take(start + 5001);
      assert(w.mixer == task && w.core == cpu && w.spanMs == 5000);
      assert(w.blocks == 431 && w.maxGapUs == 11610);
      timing.note(us + 4000, cpu, task);
      timing.note(us + 8000, cpu, task);
      w = timing.take(start + 5200);
      assert(w.blocks == 2 && w.maxGapUs == 15610);
      w = timing.take(start + 5500);
      assert(w.mixer == task && !w.blocks && !w.maxGapUs);
    }
    timing.reset(cycle * 20000u + 16000);
    const auto stopped = timing.take(cycle * 20000u + 17000);
    assert(!stopped.mixer && stopped.core == -1 && !stopped.blocks && !stopped.maxGapUs);
  }

  timing.reset(0xfffffff0u);
  timing.note(0xfffffff0u, 1, tasks);
  timing.note(0x20, 1, tasks);
  const auto wrapped = timing.take(0x10);
  assert(wrapped.maxGapUs == 48 && wrapped.spanMs == 32 && wrapped.blocks == 2);
  assert(speakerDividerHz(52, 12, 1, 2, 16, false) == 48000);
  assert(speakerDividerHz(50, 0, 0, 2, 16, false) == 50000);
  assert(!speakerDividerHz(52, 12, 1, 2, 16, true));
  assert(!speakerDividerHz(52, 12, 1, 0, 16, false));
  assert(!speakerDividerHz(52, 0, 1, 2, 16, false));
  std::puts("PASS speaker mixer timing, lifecycle resets, rollover and I2S dividers");
}
