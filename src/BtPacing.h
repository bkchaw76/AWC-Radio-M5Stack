#pragma once
#include <atomic>
#include <stdint.h>

// One producer (loopTask). The Bluetooth callback only samples the two
// atomic fields. Shortage counters belong to the existing PCM snapshot lock.
class BtPacing {
 public:
  struct Sample {
    uint32_t lastMs;
    bool reporting;
  };
  struct Shortages {
    uint32_t ageMs = 0, duringLog = 0;
    void note(Sample sample, uint32_t now) {
      if (sample.reporting) ++duringLog;
      if (sample.lastMs) {
        const uint32_t age = now - sample.lastMs;
        if (age > ageMs) ageMs = age;
      }
    }
  };

  uint32_t gapMs = 0, writeUs = 0, nonOutputUs = 0, logMs = 0;

  void interrupt() {
    active_ = false;
    lastMs_.store(0, std::memory_order_relaxed);
  }
  void beginDecode(bool eligible, uint32_t generation, uint32_t sequence) {
    if (!eligible || generation != generation_ || sequence != sequence_) interrupt();
    generation_ = generation;
    sequence_ = sequence;
    active_ = eligible;
  }
  void wrote(uint32_t now, uint32_t elapsed, bool accepted) {
    if (!active_) return;
    if (elapsed > writeUs) writeUs = elapsed;
    if (!accepted) return;
    const uint32_t previous = lastMs_.load(std::memory_order_relaxed);
    if (previous && now - previous > gapMs) gapMs = now - previous;
    lastMs_.store(now, std::memory_order_relaxed);
  }
  void decoded(uint32_t elapsed, uint32_t output) {
    if (active_ && elapsed >= output && elapsed - output > nonOutputUs)
      nonOutputUs = elapsed - output;
  }
  Sample sample() const {
    return {lastMs_.load(std::memory_order_relaxed),
            reporting_.load(std::memory_order_relaxed)};
  }
  void beginLog() { reporting_.store(true, std::memory_order_relaxed); }
  void endLog(uint32_t elapsed) {
    reporting_.store(false, std::memory_order_relaxed);
    logMs = elapsed;
    gapMs = writeUs = nonOutputUs = 0;
    // Preserve the last successful write across the report itself.
  }

 private:
  std::atomic<uint32_t> lastMs_{0};
  std::atomic<bool> reporting_{false};
  bool active_ = false;
  uint32_t generation_ = 0, sequence_ = 0;
};
