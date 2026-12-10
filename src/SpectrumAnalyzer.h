#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>

// One windowed block of mono PCM. Owned by the display task in PSRAM.
class SpectrumAnalyzer {
 public:
  static constexpr unsigned sampleCount = 1024;
  static constexpr int bandCount = 8;

  void load(const int16_t (&pcm)[sampleCount]) {
    if (!twiddlesReady) {
      for (unsigned i = 0; i <= sampleCount / 2; ++i) {
        const float phase = -6.28318530718f * i / sampleCount;
        twiddle[i] = {cosf(phase), sinf(phase)};
      }
      twiddlesReady = true;
    }

    int32_t sum = 0;
    for (int16_t sample : pcm) sum += sample;
    const float mean = float(sum) / sampleCount;
    // Write in bit-reversed order while applying the periodic Hann window.
    for (unsigned i = 0, reversed = 0; i < sampleCount; ++i) {
      const unsigned mirror = std::min(i, sampleCount - i);
      const float window = 0.5f * (1 - twiddle[mirror].real);
      bins[reversed] = {(pcm[i] - mean) * window / 32768.0f, 0};
      unsigned bit = sampleCount >> 1;
      while (bit && (reversed & bit)) {
        reversed ^= bit;
        bit >>= 1;
      }
      reversed ^= bit;
    }
  }

  void measure(unsigned sampleRate, float (&levels)[bandCount]) {
    if (sampleRate != bandRate) setBands(sampleRate);
    for (unsigned span = 2; span <= sampleCount; span *= 2) {
      const unsigned half = span / 2;
      const unsigned step = sampleCount / span;
      for (unsigned offset = 0; offset < sampleCount; offset += span) {
        for (unsigned j = 0; j < half; ++j) {
          auto& a = bins[offset + j];
          auto& b = bins[offset + j + half];
          const auto& w = twiddle[j * step];
          const float real = b.real * w.real - b.imag * w.imag;
          const float imag = b.real * w.imag + b.imag * w.real;
          b = {a.real - real, a.imag - imag};
          a = {a.real + real, a.imag + imag};
        }
      }
    }

    // A gentle display-only tilt lifts treble and gives strong bass headroom.
    static constexpr float correctionDb[bandCount] = {-5, -3.5f, -2, -0.5f, 1, 2.5f, 4, 5};
    for (int band = 0; band < bandCount; ++band) {
      float power = 0;
      for (unsigned k = edges[band]; k < edges[band + 1]; ++k) {
        power += bins[k].real * bins[k].real + bins[k].imag * bins[k].imag;
      }
      const float db = 10 * log10f(std::max(1e-12f, power * scale[band])) + correctionDb[band];
      levels[band] = std::max(0.0f, std::min(1.0f, (db + 60) / 60));
    }
  }

 private:
  struct Complex {
    float real;
    float imag;
  };

  void setBands(unsigned rate) {
    bandRate = rate;
    for (int edge = 0; edge <= bandCount; ++edge) {
      const unsigned twiceHz = 125u << edge;  // 62.5 Hz through 16 kHz, one octave each.
      const unsigned bin = (twiceHz * sampleCount + 2 * rate - 1) / (2 * rate);
      edges[edge] = std::max(1u, std::min(sampleCount / 2, bin));
    }

    // One-sided power divided by N * sum(window^2), where sum(window^2)=3N/8.
    constexpr float windowScale = 16.0f / (3.0f * sampleCount * sampleCount);
    for (int band = 0; band < bandCount; ++band) {
      float bandwidth = 0;
      for (unsigned k = edges[band]; k < edges[band + 1]; ++k) bandwidth += 1.0f / k;
      // Correct for bin quantization and the truncated top octave at lower rates.
      // Equal 1/f power per octave is the reference. Bound the correction for partial bands.
      scale[band] = bandwidth > 0 ? windowScale * std::min(2.0f, 0.69314718f / bandwidth) : 0;
    }
  }

  Complex bins[sampleCount];
  Complex twiddle[sampleCount / 2 + 1];
  unsigned edges[bandCount + 1];
  float scale[bandCount];
  unsigned bandRate = 0;
  bool twiddlesReady = false;
};
