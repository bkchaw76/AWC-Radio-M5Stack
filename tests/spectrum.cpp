#include "SpectrumAnalyzer.h"
#include "SpectrumDisplay.h"

#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstdlib>
#include <iostream>

namespace {
constexpr float tau = 6.28318530718f;
constexpr float centres[] = {88.4f, 176.8f, 353.6f, 707.1f, 1414, 2828, 5657, 11314};

void testRate(SpectrumAnalyzer& analyzer, unsigned rate) {
  int16_t pcm[SpectrumAnalyzer::sampleCount];
  float values[SpectrumAnalyzer::bandCount];

  std::fill(pcm, pcm + SpectrumAnalyzer::sampleCount, 12000);
  analyzer.load(pcm);
  analyzer.measure(rate, values);
  for (float value : values) assert(value == 0);  // DC is not bass.

  for (int band = 0; band < SpectrumAnalyzer::bandCount; ++band) {
    const float hz = std::min(centres[band], rate * 0.44f);
    for (unsigned i = 0; i < SpectrumAnalyzer::sampleCount; ++i) {
      pcm[i] = int16_t(5000 * sinf(tau * hz * i / rate));
    }
    analyzer.load(pcm);
    analyzer.measure(rate, values);
    const auto strongest = std::max_element(values, values + SpectrumAnalyzer::bandCount);
    if (strongest - values != band) {
      std::cerr << rate << " Hz, tone " << hz << ": expected band " << band
                << ", strongest " << strongest - values << '\n';
      std::exit(1);
    }
    assert(values[band] > 0.5f && values[band] < 1.0f);
  }

  for (unsigned i = 0; i < SpectrumAnalyzer::sampleCount; ++i) {
    const float phase = tau * i / rate;
    pcm[i] = int16_t(24000 * sinf(centres[0] * phase) + 1800 * sinf(centres[6] * phase));
  }
  analyzer.load(pcm);
  analyzer.measure(rate, values);
  assert(values[0] < 0.91f);
  assert(values[6] > 0.55f && values[6] > values[5] + 0.15f);
  const float bass = values[0];
  const float treble = values[6];
  for (int16_t& sample : pcm) sample /= 2;
  analyzer.load(pcm);
  analyzer.measure(rate, values);
  // Halving amplitude is a 6.02 dB reduction at either end of the display.
  assert(std::abs(bass - values[0] - 0.1003f) < 0.005f);
  assert(std::abs(treble - values[6] - 0.1003f) < 0.005f);
}

void testDisplayDynamics() {
  constexpr int height = 88;
  assert(spectrumDisplayTarget(0.15f) == 0);
  assert(std::round(spectrumDisplayTarget(0.33f) * height) == 9);
  assert(std::round(spectrumDisplayTarget(0.80f) * height) == 75);
  assert(spectrumDisplayTarget(1) == 1);
  float previous = 0;
  for (int i = 0; i <= 100; ++i) {
    const float level = spectrumDisplayTarget(i / 100.0f);
    assert(level >= previous && level <= 1);
    previous = level;
  }

  SpectrumBar bass, treble;
  bass.retarget(1, 100);
  treble.reset(0.8f, 100);
  treble.retarget(0.2f, 100);
  assert(bass.level(133) > 0.75f && bass.level(133) < 1.0f);
  assert(bass.level(142) == 1.0f);
  assert(std::abs(treble.level(190) - 0.5f) < 1e-5f);
  assert(std::abs(treble.level(280) - 0.2f) < 1e-5f);

  const float before = treble.level(166);
  treble.retarget(0.9f, 166);
  assert(treble.level(166) == before);
  assert(treble.level(199) > before && treble.level(199) < 0.9f);
  assert(treble.level(208) == 0.9f);

  const auto grown = spectrumChangedStrip(232, 20, 31);
  assert(grown.y == 201 && grown.height == 11 && grown.grow);
  const auto shrunk = spectrumChangedStrip(232, 31, 19);
  assert(shrunk.y == 201 && shrunk.height == 12 && !shrunk.grow);
  assert(spectrumChangedStrip(232, 31, 31).height == 0);
}
}  // namespace

int main() {
  SpectrumAnalyzer analyzer;
  for (unsigned rate : {22050u, 32000u, 44100u, 48000u}) testRate(analyzer, rate);
  testDisplayDynamics();
  std::cout << "Eight PCM bands at 22.05–48 kHz and spectrum display dynamics passed\n";
}
