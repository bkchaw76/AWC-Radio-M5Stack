#pragma once

#include <atomic>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

// The wire clock counts only AAC bytes. The playout clock counts only real
// bytes in the shared stereo PCM ring, excluding Bluetooth silence padding.
struct SingaporeText {
  static constexpr size_t fieldLimit = 112;
  char title[fieldLimit + 1] = {};
  char artist[fieldLimit + 1] = {};
  bool legacy = false;
};

class SingaporeMetadata {
 public:
  char requestUrl[528];

  static bool parseInterval(const char* value, uint32_t& interval) {
    interval = 0;
    if (!value || !*value) return false;
    for (; *value; ++value) {
      if (*value < '0' || *value > '9') return false;
      interval = interval * 10 + uint32_t(*value - '0');
      if (interval > 1048576) return false;
    }
    return true;
  }

  // Network task. The next HTTP session begins publishing only after the
  // decoder acknowledges the existing compressed ring boundary.
  void open(uint32_t interval) {
    interval_ = audioLeft_ = interval;
    markerLeft_ = size_ = 0;
    deferred_ = false;
    previous_ = {};
  }

  size_t strip(uint8_t* data, size_t count, uint32_t head) {
    if (!interval_) return count;
    tryPush();
    size_t in = 0, out = 0;
    while (in < count) {
      if (audioLeft_) {
        const size_t available = count - in;
        const size_t take = available < audioLeft_ ? available : audioLeft_;
        if (in != out) memmove(data + out, data + in, take);
        audioLeft_ -= take;
        in += take;
        out += take;
      } else if (!markerLeft_) {
        markerLeft_ = size_ = data[in++];
        if (!markerLeft_) audioLeft_ = interval_;
      } else {
        const size_t available = count - in;
        const size_t take = available < markerLeft_ ? available : markerLeft_;
        memcpy(marker_ + size_ - markerLeft_, data + in, take);
        in += take;
        markerLeft_ -= take;
        if (!markerLeft_) {
          marker(head + out);
          audioLeft_ = interval_;
        }
      }
    }
    return out;
  }

  // Decoder task. A normal HTTP recovery can leave old PCM playing after
  // reset; retain already mapped cues until real old PCM has played.
  void resetSession() {
    read_.store(write_.load(std::memory_order_acquire), std::memory_order_release);
    firstFrame_ = true;
    dirty_ = false;
  }

  void frame(uint32_t aacPosition, unsigned generation, bool legacy) {
    if (firstFrame_) {
      firstFrame_ = false;
      current_ = {};
      current_.generation = generation;
      current_.text.legacy = legacy;
      dirty_ = true;
    }
    auto tail = read_.load(std::memory_order_relaxed);
    const auto head = write_.load(std::memory_order_acquire);
    while (tail != head && reached(aacPosition, cues_[tail % cueCount].position)) {
      current_.text = cues_[tail++ % cueCount].text;
      dirty_ = true;
    }
    read_.store(tail, std::memory_order_release);
  }

  void wrotePcm(uint32_t start) {
    if (!dirty_) return;
    current_.position = start;
    // The final entry represents the newest transition on burst overflow.
    if (pcmSize_ == pcmCount) {
      pcm_[(pcmRead_ + pcmSize_ - 1) % pcmCount] = current_;
    } else {
      pcm_[(pcmRead_ + pcmSize_++) % pcmCount] = current_;
    }
    dirty_ = false;
  }

  void discardPcm() {
    pcmSize_ = 0;
    // The decoder can continue the same HTTP session after an output change.
    // Re-arm its current text at the first real PCM on the new output.
    dirty_ = !firstFrame_;
    publishPending_ = false;
  }

  void advance(uint32_t played) {
    while (pcmSize_ && reached(played, pcm_[pcmRead_].position + 1)) {
      pendingDisplay_ = pcm_[pcmRead_];
      pcmRead_ = (pcmRead_ + 1) % pcmCount;
      --pcmSize_;
      publishPending_ = true;
    }
    if (publishPending_ && !displayLock_.test_and_set(std::memory_order_acquire)) {
      display_ = pendingDisplay_;
      displayValid_ = true;
      publishPending_ = false;
      displayLock_.clear(std::memory_order_release);
    }
  }

  // UI task. A contended snapshot leaves the display as it was this tick.
  bool snapshot(unsigned generation, SingaporeText& text) {
    if (displayLock_.test_and_set(std::memory_order_acquire)) return false;
    if (displayValid_ && display_.generation == generation) text = display_.text;
    displayLock_.clear(std::memory_order_release);
    return true;
  }

 private:
  struct Cue {
    uint32_t position = 0;
    unsigned generation = 0;
    SingaporeText text;
  };
  static constexpr size_t cueCount = 32, pcmCount = 12;

  static bool reached(uint32_t cursor, uint32_t target) {
    return int32_t(cursor - target) >= 0;
  }

  void marker(uint32_t position) {
    if (size_ < 2 || marker_[0] > SingaporeText::fieldLimit ||
        marker_[1] > SingaporeText::fieldLimit ||
        unsigned(marker_[0]) + marker_[1] + 2 != size_) return;
    SingaporeText text{};
    memcpy(text.title, marker_ + 2, marker_[0]);
    memcpy(text.artist, marker_ + 2 + marker_[0], marker_[1]);
    if (!strcmp(text.title, previous_.title) && !strcmp(text.artist, previous_.artist)) return;
    previous_ = text;
    deferredCue_.position = position;
    deferredCue_.text = text;
    deferred_ = true;
    tryPush();
  }

  void tryPush() {
    if (!deferred_) return;
    const uint32_t head = write_.load(std::memory_order_relaxed);
    if (head - read_.load(std::memory_order_acquire) == cueCount) return;
    cues_[head % cueCount] = deferredCue_;
    write_.store(head + 1, std::memory_order_release);
    deferred_ = false;
  }

  Cue cues_[cueCount], deferredCue_;
  std::atomic<uint32_t> write_{0}, read_{0};
  uint32_t interval_ = 0, audioLeft_ = 0;
  size_t markerLeft_ = 0, size_ = 0;
  uint8_t marker_[255];
  bool deferred_ = false;
  SingaporeText previous_;

  Cue current_, pendingDisplay_, pcm_[pcmCount];
  size_t pcmRead_ = 0, pcmSize_ = 0;
  bool firstFrame_ = true, dirty_ = false, publishPending_ = false;
  std::atomic_flag displayLock_ = ATOMIC_FLAG_INIT;
  Cue display_;
  bool displayValid_ = false;
};
