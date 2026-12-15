#pragma once

#include <M5Unified.h>
#include <atomic>

#ifndef AWC_UDP_METADATA
#define AWC_UDP_METADATA 0
#endif
#ifndef AWC_UDP_ARTWORK
#define AWC_UDP_ARTWORK 0
#endif

class SingaporeMetadata;
class StationLogo;

struct DisplayResources {
  unsigned feed,view,frame,art,cache,allocations,releases,failed,deferred,minAac,stack;
};
DisplayResources displayResources();
class PeriodicReport;
void reportArtworkProgress(PeriodicReport& out);
void prepareNowPlayingMetadata();
void suspendNowPlayingNetwork();
// Display-task only. Share the existing Inter indexes and Unicode fallback.
const lgfx::IFont& setupFont(bool heading);

constexpr uint32_t spectrumFrameInterval = 33;

struct MetadataPlaybackGate {
  const char* reason;
  unsigned compressed;
  unsigned compressedRequired;
  unsigned pcm;
  unsigned pcmRequired;
  int rssi;
};

// Screen revisions cancel paints. Station revisions invalidate cached content.
struct NowPlayingRequest {
  const std::atomic<unsigned>& revision;
  unsigned generation;
  const std::atomic<unsigned>& stationRevision;
  unsigned stationGeneration;
  const std::atomic<unsigned>& selection;
  unsigned station;
  MetadataPlaybackGate (*playbackGate)(unsigned station, bool opening);
  SingaporeMetadata* singaporeMetadata;
#if AWC_UDP_ARTWORK
  const std::atomic<bool>& artworkEnabled;
#endif

  bool currentStation() const { return stationRevision.load() == stationGeneration && selection.load() == station; }
  bool current() const { return revision.load() == generation && currentStation(); }
};

void serviceNowPlaying(const NowPlayingRequest& request, const char* streamUrl,
                       const char* stationName, StationLogo* logo, bool visible, bool redraw);

// Call after handing decoded PCM to the audio output. Copies at most one frame.
void captureNowPlayingPcm(const uint8_t* data, size_t bytes, unsigned channels,
                          unsigned rate, unsigned generation);
