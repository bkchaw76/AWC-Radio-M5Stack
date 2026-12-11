#include "VolumeUi.h"
#include <assert.h>

int main() {
  using namespace volumeUi;

  assert(restoredLevel(0) == 0 && restoredLevel(65) == 65);
  assert(restoredLevel(100) == 100 && restoredLevel(255) == 100);
  assert(timeLeft(hidden, 0) == 0 && timeLeft(hidden, UINT32_MAX) == 0);
  const uint32_t first = notice(0, 0);
  assert(levelOf(first) == 0 && timeLeft(first, 0) == inactivityMs);
  const uint32_t start = UINT32_MAX - 100;
  const uint32_t last = notice(100, start);
  assert(levelOf(last) == 100 && timeLeft(last, start + 1499) == 1);
  assert(timeLeft(last, start + 1500) == 0);
  const uint32_t renewed = notice(100, start + 200);
  assert(timeLeft(renewed, start + 1500) == 200);

  assert(filledWidth(70, 0) == 0 && filledWidth(70, 65) == 46);
  assert(filledWidth(70, 100) == 70);
  for (unsigned i = 1; i <= maxLevel; ++i) {
    assert(filledWidth(70, i) >= filledWidth(70, i - 1));
  }
  assert(lightSurface(0xffff) && !lightSurface(0x0000));
  assert(!lightSurface(0x001f) && lightSurface(0x07e0));

  Preference preference;
  preference.saved = 65;
  assert(!preference.due(65, 10000, false));
  preference.adjusted(start);
  assert(!preference.due(60, start + 1499, false));
  assert(!preference.due(60, start + 1500, true));
  preference.adjusted(start + 1450);
  assert(!preference.due(60, start + 2949, false));
  assert(preference.due(60, start + 2950, false));
  assert(!preference.due(65, start + 2950, false));

  preference.finished(60, start + 2950, false);
  assert(!preference.due(60, start + 7949, false));
  assert(preference.due(60, start + 7950, false));
  preference.finished(60, start + 7950, true);
  assert(!preference.due(60, start + 10000, false));
  preference.adjusted(start + 8000);
  assert(preference.due(0, start + 9500, false));
  preference.finished(0, start + 9500, true);
  assert(!preference.due(0, start + 10000, false));
}
