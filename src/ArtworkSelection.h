#pragma once
#include "UdpArtwork.h"

namespace albumArtwork {
// Display-task state. The assembly owns the accepted ID. Only a completed
// JPEG decode binds the canvas to that ID. Page revisions are not songs.
struct ArtworkSelection {
  char title[512] = {}, artist[512] = {};
  unsigned generation = 0;
  bool active = false, hidden = false, decoded = false;
  uint8_t canvasId[artworkUdp::idSize] = {};

  bool matches(unsigned gen, const char* song, const char* who) const {
    return active && generation == gen && *song && *who &&
           !strcmp(title, song) && !strcmp(artist, who);
  }
  bool valid(const artworkUdp::Assembly& image) const {
    return active && decoded && artworkUdp::validId(image.id) &&
           !memcmp(canvasId, image.id, sizeof(canvasId));
  }
  void acceptId(artworkUdp::Assembly& image, const uint8_t* id) {
    decoded = false;
    image.begin(id);
  }
  void bindCanvas(const artworkUdp::Assembly& image) {
    memcpy(canvasId, image.id, sizeof(canvasId));
    decoded = true;
  }
  void forget(artworkUdp::Assembly& image) {
    active = hidden = decoded = false;
    memset(image.id, 0, sizeof(image.id));
    image.size = image.received = 0;
    image.crc = image.expectedCrc = 0;
  }

  enum class Restore { Canvas, Jpeg, Cache, Offer };
  Restore resume(const artworkUdp::Assembly& image, bool cacheEnabled) {
    hidden = false;
    if (valid(image)) return Restore::Canvas;
    decoded = false;
    if (active && artworkUdp::validId(image.id)) {
      if (image.verified()) return Restore::Jpeg;
      if (cacheEnabled) return Restore::Cache;
    }
    return Restore::Offer;
  }
};
}  // namespace albumArtwork
