#pragma once

#include <M5Unified.h>
#include <atomic>

void prepareNowPlayingMetadata();
void suspendNowPlayingMetadata();

struct MetadataPlaybackGate {
  const char* reason;
  unsigned compressed;
  unsigned compressedRequired;
  unsigned pcm;
  unsigned pcmRequired;
  int rssi;
};

// Called only by the display task. The revision invalidates work on navigation.
struct NowPlayingRequest {
  const std::atomic<unsigned>& revision;
  unsigned generation;
  unsigned station;
  MetadataPlaybackGate (*playbackGate)(unsigned station, bool opening);

  bool current() const { return revision.load() == generation; }
};

void serviceNowPlaying(const NowPlayingRequest& request, const char* streamUrl,
                       const char* stationName, M5Canvas* logo, bool redraw);

// Call after handing decoded PCM to the audio output. Copies at most one frame.
void captureNowPlayingPcm(const uint8_t* data, size_t bytes, unsigned channels,
                          unsigned rate, unsigned generation);
