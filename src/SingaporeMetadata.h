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

  struct Diagnostics {
    uint32_t http, appliedHttp, received, queued, mapped, applied, discarded;
    uint32_t noChange, invalid, duplicate, receivedEmpty, outputState;
  };

  Diagnostics diagnostics() const {
    return {diagHttp_.load(std::memory_order_relaxed),
            diagAppliedHttp_.load(std::memory_order_relaxed),
            diagReceived_.load(std::memory_order_relaxed),
            diagQueued_.load(std::memory_order_relaxed),
            diagMapped_.load(std::memory_order_relaxed),
            diagApplied_.load(std::memory_order_relaxed),
            diagDiscarded_.load(std::memory_order_relaxed),
            diagNoChange_.load(std::memory_order_relaxed),
            diagInvalid_.load(std::memory_order_relaxed),
            diagDuplicate_.load(std::memory_order_relaxed),
            diagReceivedEmpty_.load(std::memory_order_relaxed),
            diagOutputState_.load(std::memory_order_relaxed)};
  }

  // Empty mask: bit 0 is title, bit 1 is artist. 4 means no cue observed.
  static unsigned emptyMask(const SingaporeText& text) {
    return unsigned(!text.title[0]) | (unsigned(!text.artist[0]) << 1);
  }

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
  void open(uint32_t interval, uint32_t http = 0, bool nativeIcy = false) {
    native_ = nativeIcy;
    noteDiscarded(unsigned(deferred_) + unsigned(markerLeft_ != 0));
    diagHttp_.store(http, std::memory_order_relaxed);
    diagReceivedEmpty_.store(4, std::memory_order_relaxed);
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
        markerLeft_ = size_ = size_t(data[in++]) * (native_ ? 16u : 1u);
        if (!markerLeft_) {
          audioLeft_ = interval_;
          diagNoChange_.fetch_add(1, std::memory_order_relaxed);
        }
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
    const uint32_t head = write_.load(std::memory_order_acquire);
    noteDiscarded(head - read_.load(std::memory_order_relaxed) + unsigned(dirty_ && current_.wire));
    read_.store(head, std::memory_order_release);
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
      noteDiscarded(dirty_ && current_.wire);
      const auto& cue = cues_[tail++ % cueCount];
      current_.text = cue.text;
      current_.traceHttp = cue.traceHttp;
      current_.wire = true;
      dirty_ = true;
    }
    read_.store(tail, std::memory_order_release);
  }

  void wrotePcm(uint32_t start) {
    if (!dirty_) return;
    current_.position = start;
    if (current_.wire) diagMapped_.fetch_add(1, std::memory_order_relaxed);
    // The final entry represents the newest transition on burst overflow.
    if (pcmSize_ == pcmCount) {
      auto& last = pcm_[(pcmRead_ + pcmSize_ - 1) % pcmCount];
      noteDiscarded(last.wire);
      last = current_;
    } else {
      pcm_[(pcmRead_ + pcmSize_++) % pcmCount] = current_;
    }
    dirty_ = false;
  }

  void discardPcm() {
    unsigned dropped = unsigned(publishPending_ && pendingDisplay_.wire);
    for (size_t i = 0; i < pcmSize_; ++i) dropped += pcm_[(pcmRead_ + i) % pcmCount].wire;
    noteDiscarded(dropped);
    pcmSize_ = 0;
    // The decoder can continue the same HTTP session after an output change.
    // Re-arm its current text at the first real PCM on the new output.
    dirty_ = !firstFrame_;
    publishPending_ = false;
  }

  void advance(uint32_t played) {
    while (pcmSize_ && reached(played, pcm_[pcmRead_].position + 1)) {
      noteDiscarded(publishPending_ && pendingDisplay_.wire);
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
      diagOutputState_.store((pendingDisplay_.generation << 3) | emptyMask(pendingDisplay_.text),
                             std::memory_order_relaxed);
      diagAppliedHttp_.store(pendingDisplay_.traceHttp, std::memory_order_relaxed);
      if (pendingDisplay_.wire) diagApplied_.fetch_add(1, std::memory_order_relaxed);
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
    uint32_t traceHttp = 0;
    SingaporeText text;
    bool wire = false;
  };
  static constexpr size_t cueCount = 32, pcmCount = 12;

  static bool reached(uint32_t cursor, uint32_t target) {
    return int32_t(cursor - target) >= 0;
  }

  void noteDiscarded(unsigned count) {
    if (count) diagDiscarded_.fetch_add(count, std::memory_order_relaxed);
  }

  static void copyField(char* out,const char* from,const char* end) {
    while (from<end && (*from==' ' || *from=='\t')) ++from;
    while (end>from && (end[-1]==' ' || end[-1]=='\t')) --end;
    size_t n=size_t(end-from);
    if(n>SingaporeText::fieldLimit) {
      n=SingaporeText::fieldLimit;
      while(n && (uint8_t(from[n])&0xc0)==0x80) --n;
    }
    memcpy(out,from,n);
    out[n]=0;
  }

  void marker(uint32_t position) {
    diagReceived_.fetch_add(1, std::memory_order_relaxed);
    SingaporeText text{};
    if(native_) {
      marker_[size_]=0;
      const char* value=strstr(reinterpret_cast<const char*>(marker_),"StreamTitle='");
      if(!value) {diagNoChange_.fetch_add(1,std::memory_order_relaxed);return;}
      value+=13;
      const char* end=strstr(value,"';");
      if(!end) {diagInvalid_.fetch_add(1,std::memory_order_relaxed);return;}
      const char* split=strstr(value," - ");
      if(split && split<end && end-split>=3) {
        copyField(text.artist,value,split);
        copyField(text.title,split+3,end);
      }
      // Empty/non-song titles clear both fields at the corresponding AAC byte.
    } else {
      if (size_ < 2 || marker_[0] > SingaporeText::fieldLimit ||
          marker_[1] > SingaporeText::fieldLimit ||
          unsigned(marker_[0]) + marker_[1] + 2 != size_) {
        diagReceivedEmpty_.store(4, std::memory_order_relaxed);
        diagInvalid_.fetch_add(1, std::memory_order_relaxed);
        return;
      }
      memcpy(text.title, marker_ + 2, marker_[0]);
      memcpy(text.artist, marker_ + 2 + marker_[0], marker_[1]);
    }
    diagReceivedEmpty_.store(emptyMask(text), std::memory_order_relaxed);
    if (!strcmp(text.title, previous_.title) && !strcmp(text.artist, previous_.artist)) {
      diagDuplicate_.fetch_add(1, std::memory_order_relaxed);
      return;
    }
    noteDiscarded(deferred_);
    previous_ = text;
    deferredCue_.position = position;
    deferredCue_.traceHttp = diagHttp_.load(std::memory_order_relaxed);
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
    diagQueued_.fetch_add(1, std::memory_order_relaxed);
    deferred_ = false;
  }

  Cue cues_[cueCount], deferredCue_;
  std::atomic<uint32_t> write_{0}, read_{0};
  uint32_t interval_ = 0, audioLeft_ = 0;
  size_t markerLeft_ = 0, size_ = 0;
  // The native ICY size byte counts 16-byte units. Object lives in PSRAM.
  uint8_t marker_[255 * 16 + 1];
  bool native_ = false;
  bool deferred_ = false;
  SingaporeText previous_;

  Cue current_, pendingDisplay_, pcm_[pcmCount];
  size_t pcmRead_ = 0, pcmSize_ = 0;
  bool firstFrame_ = true, dirty_ = false, publishPending_ = false;
  std::atomic_flag displayLock_ = ATOMIC_FLAG_INIT;
  Cue display_;
  bool displayValid_ = false;

  // Counters are per boot. The display task samples them without waiting on
  // either audio task. The output generation and empty flags share one word.
  std::atomic<uint32_t> diagHttp_{0}, diagAppliedHttp_{0}, diagReceived_{0}, diagQueued_{0}, diagMapped_{0};
  std::atomic<uint32_t> diagApplied_{0}, diagDiscarded_{0}, diagNoChange_{0}, diagInvalid_{0};
  std::atomic<uint32_t> diagDuplicate_{0}, diagReceivedEmpty_{4}, diagOutputState_{4};
};
