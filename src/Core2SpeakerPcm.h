#pragma once

#include <Arduino.h>
#include <M5Unified.h>
#include <esp_heap_caps.h>

// The M5Unified mixer reads PCM in software. Its own I2S DMA buffers
// remain in internal RAM, while these source blocks can live in PSRAM.
class Core2SpeakerPcm {
 public:
  bool begin(int volumePercent) {
    if (active()) return true;
    blocks_ = static_cast<Block*>(heap_caps_malloc(
        sizeof(Block) * blockCount, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (!blocks_) return false;
    setVolume(volumePercent);
    if (M5.Speaker.begin()) return true;
    end();
    return false;
  }

  void end() {
    if (!blocks_) return;
    // end() joins the mixer and releases I2S before it can forget any
    // queued block. No mixer task can reference the freed PSRAM afterward.
    M5.Speaker.end();
    heap_caps_free(blocks_);
    blocks_ = nullptr;
    block_ = filled_ = sampleRate_ = 0;
  }

  bool active() const { return blocks_ != nullptr; }

  void setVolume(int percent) {
    M5.Speaker.setVolume(static_cast<uint8_t>((percent * 255 + 50) / 100));
  }

  // Let the at-most-two submitted blocks drain during the station prefill.
  void discardPartial() { filled_ = 0; }

  unsigned queuedStereoBytes() const {
    return M5.Speaker.isPlaying(channel) * framesPerBlock * 4;
  }

  size_t write(const uint8_t* data, size_t length, unsigned channels, unsigned rate) {
    if (!active() || (channels != 1 && channels != 2) || !rate) return 0;
    if (rate != sampleRate_) {
      discardPartial();
      sampleRate_ = rate;
    }
    const size_t frameBytes = channels * sizeof(int16_t);
    size_t consumed = 0;
    while (length - consumed >= frameBytes) {
      if (filled_ == framesPerBlock && !submit()) return consumed;
      const size_t frames = min((length - consumed) / frameBytes, framesPerBlock - filled_);
      auto* output = blocks_[block_].samples + filled_;
      const auto* input = data + consumed;
      for (size_t i = 0; i < frames; ++i, input += frameBytes) {
        int16_t left;
        memcpy(&left, input, sizeof(left));
        if (channels == 2) {
          int16_t right;
          memcpy(&right, input + sizeof(left), sizeof(right));
          output[i] = (static_cast<int32_t>(left) + right) / 2;
        } else {
          output[i] = left;
        }
      }
      filled_ += frames;
      consumed += frames * frameBytes;
    }
    if (filled_ == framesPerBlock) submit();
    return consumed;
  }

 private:
  static constexpr uint8_t channel = 0;
  static constexpr size_t framesPerBlock = 512;
  // The speaker holds up to two blocks per channel. The single producer
  // rotates through three so it never overwrites a block still in use.
  static constexpr size_t blockCount = 3;
  struct Block { int16_t samples[framesPerBlock]; };
  Block* blocks_ = nullptr;
  size_t block_ = 0;
  size_t filled_ = 0;
  unsigned sampleRate_ = 0;

  bool submit() {
    const uint32_t started = millis();
    while (M5.Speaker.isPlaying(channel) >= 2) {
      if (millis() - started >= 100) return false;
      delay(1);
    }
    if (!M5.Speaker.playRaw(blocks_[block_].samples, framesPerBlock, sampleRate_, false, 1, channel))
      return false;
    block_ = (block_ + 1) % blockCount;
    filled_ = 0;
    return true;
  }
};
