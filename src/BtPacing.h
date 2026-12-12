#pragma once
#include <atomic>
#include <stdint.h>

// One producer (loopTask). The Bluetooth callback only samples the
// atomic fields. Shortage counters belong to the existing PCM snapshot lock.
class BtPacing {
 public:
  struct Sample {
    uint32_t lastMs;
    bool reporting;
    uint32_t completed;
  };
  struct Shortages {
    uint32_t ageMs = 0, duringLog = 0;
    uint32_t at = 0, occupancy = 0, sinceEnd = UINT32_MAX;
    void note(Sample sample, uint32_t now, uint32_t fill) {
      at = now;
      occupancy = fill;
      sinceEnd = sample.completed ? now - sample.completed : UINT32_MAX;
      if (sample.reporting) ++duringLog;
      if (sample.lastMs) {
        const uint32_t age = now - sample.lastMs;
        if (age > ageMs) ageMs = age;
      }
    }
  };

  uint32_t gapMs = 0, writeUs = 0, nonOutputUs = 0, logMs = 0;

  // Producer owns the interval peaks. Callback supplies the last shortage
  // time. Report completion means final UART submission, not wire idle.
  uint32_t refillAt = 0, refillMs = 0, afterReport = UINT32_MAX;
  uint32_t maxPolls = 0;
  void shortage(uint32_t at) { pending_.store(at); }
  void completed(uint32_t now) { completed_.store(now); }
  void interrupt() {
    pending_.store(0);
    observedEnd_ = completed_.load();
    active_ = false;
    lastMs_.store(0, std::memory_order_relaxed);
  }
  void beginDecode(bool eligible, uint32_t generation, uint32_t sequence) {
    if (!eligible || generation != generation_ || sequence != sequence_) interrupt();
    generation_ = generation;
    sequence_ = sequence;
    active_ = eligible;
  }
  void writeCost(uint32_t elapsed) {
    if (!active_) return;
    if (elapsed > writeUs) writeUs = elapsed;
  }
  void published(uint32_t now, uint32_t polls) {
    if (!active_) return;
    if (polls > maxPolls) maxPolls = polls;
    const uint32_t end = completed_.load();
    if (end && end != observedEnd_ && int32_t(now-end) >= 0) {
      observedEnd_ = end;
      afterReport = now-end;
    }
    uint32_t at = pending_.load();
    if (at && int32_t(now-at) >= 0 && pending_.compare_exchange_strong(at,0)) {
      refillAt = at;
      refillMs = now-at;
    }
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
            reporting_.load(std::memory_order_relaxed), completed_.load()};
  }
  void beginLog() { reporting_.store(true, std::memory_order_relaxed); }
  void endLog(uint32_t elapsed) {
    reporting_.store(false, std::memory_order_relaxed);
    logMs = elapsed;
    gapMs = writeUs = nonOutputUs = maxPolls = 0;
    refillAt = refillMs = 0;
    afterReport = UINT32_MAX;
    // Preserve the last successful write across the report itself.
  }

 private:
  uint32_t observedEnd_ = 0;
  std::atomic<uint32_t> pending_{0}, completed_{0};
  std::atomic<uint32_t> lastMs_{0};
  std::atomic<bool> reporting_{false};
  bool active_ = false;
  uint32_t generation_ = 0, sequence_ = 0;
};
