#pragma once

#include <M5Unified.h>
#include <atomic>

// Called only by the display task. The revision invalidates work on navigation.
struct NowPlayingRequest {
  const std::atomic<unsigned>& revision;
  unsigned generation;
  unsigned station;
  bool (*playbackSafe)(unsigned station, bool artwork, bool opening);

  bool current() const { return revision.load() == generation; }
};

void serviceNowPlaying(const NowPlayingRequest& request, const char* streamUrl,
                       const char* stationName, M5Canvas* logo, bool redraw);
