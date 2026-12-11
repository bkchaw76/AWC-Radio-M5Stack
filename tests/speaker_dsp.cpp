#include "Core2SpeakerDsp.h"

#include <cassert>
#include <cmath>

static double measureGain(unsigned sampleRate, unsigned frequency) {
  Core2SpeakerDsp dsp;
  dsp.reset(sampleRate);
  uint32_t limited = 0;
  double inputPower = 0.0;
  double outputPower = 0.0;
  for (unsigned n = 0; n < sampleRate; ++n) {
    const auto input = static_cast<int16_t>(12000 * std::sin(
        2.0 * 3.14159265358979323846 * frequency * n / sampleRate));
    const auto output = dsp.process(input, input, limited);
    if (n >= sampleRate / 2) {
      inputPower += double(input) * input;
      outputPower += double(output) * output;
    }
  }
  assert(limited == 0);
  return std::sqrt(outputPower / inputPower);
}

int main() {
  static_assert(Core2SpeakerDsp::i2sPeakLimit < INT16_MAX, "Reserve I2S headroom");
  const unsigned rates[] = {22050, 32000, 44100, 48000};
  for (unsigned rate : rates) {
    assert(measureGain(rate, 50) < 0.30);
    const double corner = measureGain(rate, 175);
    assert(corner > 0.69 && corner < 0.72);
    assert(measureGain(rate, 1000) > 0.95);

    Core2SpeakerDsp dsp;
    dsp.reset(rate);
    uint32_t limited = 0;
    assert(dsp.process(16000, -16000, limited) == 0);
    assert(dsp.process(0, 0, limited) == 0);
    assert(limited == 0);

    for (unsigned i = 0; i < rate; ++i) {
      const int16_t sample = i < rate / 2 ? INT16_MAX : INT16_MIN;
      const int16_t output = dsp.process(sample, sample, limited);
      const int magnitude = std::abs(int(output));
      assert(magnitude <= Core2SpeakerDsp::pcmPeakLimit);
      assert(magnitude * Core2SpeakerDsp::mixerMagnification <= 8 * Core2SpeakerDsp::i2sPeakLimit);
      if (i == 0) assert(output > 0 && limited == 1);
      if (i == rate / 2) assert(output < 0);
      if (i == rate - 1) assert(std::abs(int(output)) <= 1);
    }
    assert(limited > 0);
    dsp.reset(rate);
    assert(dsp.process(0, 0, limited) == 0);
  }
}
