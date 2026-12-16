#pragma once

#include <Arduino.h>
#include <M5Unified.h>
#include <atomic>
#include <esp_heap_caps.h>
#include "AudioTools/Communication/A2DPStream.h"
#include "Core2SpeakerDsp.h"
#include "SpeakerTiming.h"
#include <soc/i2s_struct.h>

class Core2SpeakerPcm {
 public:
  struct Diagnostics {
    unsigned queued;
    uint32_t underruns;
    uint32_t enqueueFailures;
    uint32_t sourceRailFrames;
    uint32_t limitedFrames;
  };

  // Lifecycle methods run on the decode task with both PCM readers paused.
  bool begin(int volumePercent) {
    if (active()) return true;
    end();
    blocks_ = static_cast<Block*>(heap_caps_malloc(
        sizeof(Block) * blockCount, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (!blocks_) return false;
    M5.Speaker.setBufferReleaseCallback(this, released);
    setVolume(volumePercent);
    timing_.reset(millis());
    running_ = M5.Speaker.begin();
    if (running_ && xTaskCreatePinnedToCore(
          feedTask, "awc-speaker", 3072, this, 3, &feeder_, 1) == pdPASS) {
      return true;
    }
    end();
    return false;
  }

  void end() {
    if (!blocks_) return;
    // Stop the mixer/DMA before deleting the feeder or freeing source blocks.
    M5.Speaker.end();
    M5.Speaker.setBufferReleaseCallback(nullptr, nullptr);
    if (feeder_) vTaskDelete(feeder_);
    feeder_ = nullptr;
    heap_caps_free(blocks_);
    blocks_ = nullptr;
    running_ = false;
    resetBlocks();
  }

  bool active() const { return running_; }

  bool flush() {
    if (!active()) return false;
    // Stop queued and already rendered PCM at a station/format boundary.
    M5.Speaker.end();
    resetBlocks();
    running_ = M5.Speaker.begin();
    return running_;
  }

  bool prepareRate(unsigned rate) {
    if (!active() || !rate) return false;
    if (sampleRate_ == rate) return true;
    audio_tools::awc_pcm_pause();
    if (sampleRate_) {
      audio_tools::awc_pcm_discard_ring();
      audio_tools::a2dp_buffer.clear();
      if (!flush()) return false;
    }
    sampleRate_ = rate;
    dsp_.reset(rate);
    audio_tools::awc_pcm_resume(audio_tools::AwcPcmReader::Speaker);
    return true;
  }

  size_t write(const uint8_t* data, size_t bytes) {
    auto& ring = audio_tools::a2dp_buffer;
    const uint32_t started = millis();
    while (static_cast<size_t>(ring.availableForWrite()) < bytes) {
      if (millis() - started >= 100) return 0;
      delay(1);
    }
    const size_t accepted = ring.writeArray(data, bytes);
    xTaskNotifyGive(feeder_);
    return accepted;
  }

  void setVolume(int percent) {
    M5.Speaker.setVolume(static_cast<uint8_t>((percent * 255 + 50) / 100));
  }

  // Called only on loopTask, which also owns begin/end/flush. A release
  // proves spk_task has programmed the clock and supplies its real handle.
  template<class Report>
  void reportMixer(Report& report) {
    if (!active()) return;
    const auto w = timing_.take(millis());
    const auto cfg = M5.Speaker.config();
    const int feederFree = feeder_ ? int(uxTaskGetStackHighWaterMark(feeder_)) : -1;
    const int mixerFree = w.mixer ? int(uxTaskGetStackHighWaterMark(w.mixer)) : -1;
    report.printf("[SPK MIX] cpu=%d in_hz=%u out_cfg_hz=%u span_ms=%u blocks=%u max_gap_us=%u stack_f/m=%d/%d\n",
                  w.core, sampleRate_, unsigned(cfg.sample_rate), unsigned(w.spanMs),
                  unsigned(w.blocks), unsigned(w.maxGapUs), feederFree, mixerFree);
    if (!w.mixer) return;
    const auto& dev = cfg.i2s_port == I2S_NUM_1 ? I2S1 : I2S0;
    const unsigned n = dev.clkm_conf.clkm_div_num;
    const unsigned a = dev.clkm_conf.clkm_div_a;
    const unsigned b = dev.clkm_conf.clkm_div_b;
    const unsigned apll = dev.clkm_conf.clka_en;
    const unsigned m = dev.sample_rate_conf.tx_bck_div_num;
    const unsigned bits = dev.sample_rate_conf.tx_bits_mod;
    report.printf("[SPK I2S] port=%u n=%u a=%u b=%u bck=%u bits=%u apll=%u div_hz=%u\n",
                  unsigned(cfg.i2s_port), n, a, b, m, bits, apll,
                  speakerDividerHz(n, a, b, m, bits, apll != 0));
  }

  uint32_t pendingUnderruns() const {
    return underruns_.load(std::memory_order_relaxed);
  }
  Diagnostics snapshot() {
    return {static_cast<unsigned>(M5.Speaker.isPlaying(channel)),
            underruns_.exchange(0, std::memory_order_relaxed),
            enqueueFailures_.exchange(0, std::memory_order_relaxed),
            sourceRailFrames_.exchange(0, std::memory_order_relaxed),
            limitedFrames_.exchange(0, std::memory_order_relaxed)};
  }

 private:
  static constexpr uint8_t channel = 0;
  static constexpr size_t framesPerBlock = 512;
  static constexpr size_t stereoFrameBytes = 2 * sizeof(int16_t);
  static constexpr size_t bytesPerBlock = framesPerBlock * stereoFrameBytes;
  static constexpr size_t blockCount = 3;
  static constexpr size_t framesPerRead = 128;
  static_assert(framesPerBlock % framesPerRead == 0, "Use whole PCM reads");

  struct Block {
    int16_t samples[framesPerBlock];
    uint32_t endPosition;
  };
  Block* blocks_ = nullptr;
  std::atomic<bool> busy_[blockCount]{{false}, {false}, {false}};
  TaskHandle_t feeder_ = nullptr;
  bool running_ = false;
  bool priming_ = true;
  size_t block_ = 0;
  unsigned sampleRate_ = 0;
  Core2SpeakerDsp dsp_;
  SpeakerTiming<TaskHandle_t> timing_;
  std::atomic<uint32_t> underruns_{0}, enqueueFailures_{0};
  std::atomic<uint32_t> sourceRailFrames_{0}, limitedFrames_{0};

  void resetBlocks() {
    // Called after end() joins the mixer. Cancelled requests may have no callback.
    for (auto& busy : busy_) busy.store(false, std::memory_order_relaxed);
    timing_.reset(millis());
    block_ = sampleRate_ = 0;
    priming_ = true;
  }

  static void released(void* arg, const void* pcm, uint8_t releasedChannel) {
    if (releasedChannel != channel) return;
    auto& self = *static_cast<Core2SpeakerPcm*>(arg);
    for (size_t i = 0; i < blockCount; ++i) {
      if (pcm == self.blocks_[i].samples) {
        if (self.busy_[i].load(std::memory_order_acquire)) {
          self.timing_.note(micros(), xPortGetCoreID(), xTaskGetCurrentTaskHandle());
          audio_tools::awc_pcm_played.store(self.blocks_[i].endPosition, std::memory_order_release);
        }
        self.busy_[i].store(false, std::memory_order_release);
        if (self.feeder_) xTaskNotifyGive(self.feeder_);
        return;
      }
    }
  }

  static void feedTask(void* arg) {
    auto& self = *static_cast<Core2SpeakerPcm*>(arg);
    for (;;) {
      if (audio_tools::awc_pcm_claim(audio_tools::AwcPcmReader::Speaker)) {
        self.feed();
        audio_tools::awc_pcm_release();
      }
      ulTaskNotifyTake(pdTRUE, 1);
    }
  }

  void feed() {
    if (!sampleRate_) return;
    const size_t queued = M5.Speaker.isPlaying(channel);
    if (queued >= 2 || busy_[block_].load(std::memory_order_acquire)) return;
    auto& ring = audio_tools::a2dp_buffer;
    const size_t available = ring.available();
    if (priming_) {
      if (available < 2 * bytesPerBlock) return;
    } else if (available < bytesPerBlock) {
      if (!queued) {
        underruns_.fetch_add(1, std::memory_order_relaxed);
        priming_ = true;
      }
      return;
    }

    int16_t stereo[framesPerRead * 2];
    auto& block = blocks_[block_];
    uint32_t sourceRailFrames = 0;
    uint32_t limitedFrames = 0;
    // The only reader holds the claim and the complete stereo block was
    // available before the first read. No reset can occur between reads.
    for (size_t i = 0; i < framesPerBlock; i += framesPerRead) {
      const size_t received = ring.readArray(reinterpret_cast<uint8_t*>(stereo), sizeof(stereo));
      block.endPosition = audio_tools::awc_pcm_note_pull(received);
      if (received != sizeof(stereo)) {
        priming_ = true;
        underruns_.fetch_add(1, std::memory_order_relaxed);
        return;
      }
      for (size_t j = 0; j < framesPerRead; ++j) {
        const int16_t left = stereo[2*j];
        const int16_t right = stereo[2*j+1];
        sourceRailFrames += left == INT16_MIN || left == INT16_MAX ||
                            right == INT16_MIN || right == INT16_MAX;
        block.samples[i+j] = dsp_.process(left, right, limitedFrames);
      }
    }
    if (sourceRailFrames) sourceRailFrames_.fetch_add(sourceRailFrames, std::memory_order_relaxed);
    if (limitedFrames) limitedFrames_.fetch_add(limitedFrames, std::memory_order_relaxed);
    busy_[block_].store(true, std::memory_order_release);
    if (!M5.Speaker.playRaw(block.samples, framesPerBlock, sampleRate_, false, 1, channel)) {
      busy_[block_].store(false, std::memory_order_release);
      priming_ = true;
      enqueueFailures_.fetch_add(1, std::memory_order_relaxed);
      return;
    }
    priming_ = false;
    block_ = (block_ + 1) % blockCount;
  }
};
