#pragma once

#include <atomic>
#include <stdint.h>

// Shared between the existing controls, display worker, and stream task.
struct ArtworkControl {
  // Low bit selects logo-only mode. Each station or mode change advances the token.
  std::atomic<uint32_t> revision{0};
  std::atomic<uint32_t> bounds{0};
  std::atomic<bool> httpBusy{false};
  std::atomic<bool> streamReady{false};
};

void serviceArtwork(const char* streamUrl, ArtworkControl& control, uint32_t revision,
                    void (*drawName)(unsigned), unsigned station);
