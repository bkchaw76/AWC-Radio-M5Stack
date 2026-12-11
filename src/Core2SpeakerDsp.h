#pragma once

#include <stdint.h>

// This runs on the speaker feeder after reading the shared PCM ring.
class Core2SpeakerDsp {
 public:
  static constexpr uint8_t mixerMagnification = 11;
  static constexpr int32_t i2sPeakLimit = 32256;
  // The M5Unified mono mixer sums two copies and has at most
  // magnification / 8 gain at full master and channel volume.
  // Budget for that gain even if the volume changes after we queue PCM.
  static constexpr int32_t pcmPeakLimit = i2sPeakLimit * 8 / mixerMagnification;

  void reset(unsigned sampleRate) {
    // One-pole high-pass. Compute the coefficient once per input format.
    constexpr float cornerRadians = 2.0f * 3.14159265358979323846f * 175.0f;
    lowPassStep_ = cornerRadians / (sampleRate + cornerRadians);
    lowPass_ = 0.0f;
  }

  int16_t process(int16_t left, int16_t right, uint32_t& limitedFrames) {
    const float mono = (static_cast<int32_t>(left) + right) * 0.5f;
    lowPass_ += lowPassStep_ * (mono - lowPass_);
    const int32_t sample = static_cast<int32_t>(mono - lowPass_);
    const int32_t magnitude = sample < 0 ? -sample : sample;
    if (magnitude <= knee) return static_cast<int16_t>(sample);

    ++limitedFrames;
    // Unity slope at the knee, then compress smoothly toward the ceiling.
    const int32_t excess = magnitude - knee;
    const int32_t limited = knee + headroom * excess / (headroom + excess);
    return static_cast<int16_t>(sample < 0 ? -limited : limited);
  }

 private:
  static constexpr int32_t headroom = 3072;
  static constexpr int32_t knee = pcmPeakLimit - headroom;
  float lowPassStep_ = 0.0f;
  float lowPass_ = 0.0f;
};
