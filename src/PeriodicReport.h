#pragma once
#include <atomic>
#include <stdint.h>
#include <stdio.h>
#include <stdarg.h>
#include <string.h>

// One producer formats a frozen snapshot in caller-owned PSRAM. Only the
// display task touches the UART. A slow consumer extends the sample interval.
class PeriodicReport {
  enum State : unsigned { Empty, Ready, Granted, Done };
  std::atomic<unsigned> state{Empty};
  char *data = nullptr;
  size_t capacity = 0, used = 0, cursor = 0;
  bool failed = false, eventOnly = false;
 public:
  uint32_t startFill = 0, endFill = 0, duration = 0, formatUs = 0, maxSendUs = 0;
  uint32_t started = 0, errors = 0;
  void attach(char *storage, size_t size) {
    data = storage;
    capacity = size;
  }
  bool idle() const { return data && state.load() == Empty; }
  void printf(const char *fmt, ...) {
    if (failed) return;
    va_list ap;
    va_start(ap,fmt);
    int n = vsnprintf(data+used,capacity-used,fmt,ap);
    va_end(ap);
    if (n <= 0 || size_t(n) >= capacity-used || data[used+n-1] != '\n') {
      failed = true;
      return;
    }
    used += size_t(n);
  }
  // An event borrows the same idle slot without replacing periodic timing
  // or signalling a periodic report completion to Bluetooth pacing.
  bool publishEvent() { return publish(0,0,0,true); }
  bool publish(uint32_t now, uint32_t fill, uint32_t cost, bool event = false) {
    if (failed || !used) {
      ++errors;
      used = 0;
      failed = false;
      return false;
    }
    cursor = 0;
    eventOnly = event;
    if (!eventOnly) {
      started = now;
      startFill = fill;
      formatUs = cost;
      maxSendUs = 0;
    }
    state.store(Ready);
    return true;
  }
  void grant() {
    if (state.load() == Ready) state.store(Granted);
  }
  // No check-then-write on the PCM producer. FIFO space is only a hint.
  // Submit a whole line under one HardwareSerial driver lock.
  template<class Port, class Clock, class Finish>
  void service(Port& port, Clock clockUs, Finish finish) {
    if (state.load() != Granted) return;
    const char *line = data+cursor;
    size_t bytes = size_t(strchr(line,'\n')-line)+1;
    uint32_t before = clockUs();
    if (port.availableForWrite() < int(bytes < 120 ? bytes : 120)) return;
    size_t n = port.write(reinterpret_cast<const uint8_t*>(line),bytes);
    uint32_t took = clockUs()-before;
    if (!eventOnly && took > maxSendUs) maxSendUs = took;
    if (n > bytes) n = bytes;
    cursor += n;
    if (cursor == used) {
      if (!eventOnly) finish();
      used = 0;
      state.store(Done);
    } else {
      state.store(Ready);
    }
  }
  bool collect() {
    if (state.load() != Done) return false;
    state.store(Empty);
    return true;
  }
};
