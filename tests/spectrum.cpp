#include "SpectrumAnalyzer.h"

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
}  // namespace

int main() {
  SpectrumAnalyzer analyzer;
  for (unsigned rate : {22050u, 32000u, 44100u, 48000u}) testRate(analyzer, rate);
  std::cout << "Eight PCM bands, DC rejection, bass headroom and treble response passed at 22.05–48 kHz\n";
}
