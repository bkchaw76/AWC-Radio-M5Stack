#include "NowPlaying.h"
#include "InterFonts.generated.h"
#include "SpectrumAnalyzer.h"
#include "SpectrumDisplay.h"
#include "MetadataUdpPacket.h"
#include "StationLogo.h"
#include "UdpArtwork.h"

#include <ArduinoJson.h>
#include <esp_heap_caps.h>
#include <esp_system.h>
#include <lwip/sockets.h>
#include <algorithm>
#include <cerrno>
#include <cmath>
#include <fcntl.h>
#include <lgfx/v1/misc/DataWrapper.hpp>
#include <lgfx/utility/lgfx_tjpgd.h>
#include <new>
#include <sys/stat.h>
#include <unistd.h>

namespace {
constexpr int screenWidth = 320;
constexpr int screenHeight = 240;
constexpr int artworkLeft = 12;
constexpr int artworkTop = 28;
constexpr int artworkSide = 116;
constexpr int metadataLeft = 140;
constexpr int metadataTop = 38;
constexpr int metadataBottom = 132;
constexpr int metadataWidth = 176;
// Keep the original horizontal spectrum geometry.
constexpr int spectrumLeft = 12;
constexpr int spectrumTop = artworkTop + artworkSide;
constexpr int spectrumBaseline = 232;
constexpr int spectrumWidth = 288;
constexpr int spectrumHeight = spectrumBaseline - spectrumTop;
constexpr int bandCount = SpectrumAnalyzer::bandCount;
constexpr uint32_t spectrumMeasureInterval = 80;
constexpr uint16_t background = 0x1083;  // Original Now Playing dark theme.
constexpr uint16_t panelColor = 0x2128;
constexpr uint16_t blue = 0x045f;
constexpr size_t headerLimit = 2048;
constexpr size_t metadataLimit = 4096;
constexpr size_t requestLimit = 640;
constexpr uint32_t internalCaps = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
constexpr uint32_t psramCaps = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;
constexpr char serverHost[] = "192.168.8.8:8088";
constexpr char serverPrefix[] = "http://192.168.8.8:8088";
sockaddr_in metadataServer(uint16_t port) {
  sockaddr_in peer{};
  peer.sin_family = AF_INET;
  peer.sin_port = htons(port);
  peer.sin_addr.s_addr = htonl(0xc0a80808u);  // 192.168.8.8
  return peer;
}

struct SpectrumFrame {
  static constexpr unsigned samples = SpectrumAnalyzer::sampleCount;
  int16_t mono[samples];
  unsigned count = 0;
  unsigned rate = 0;
  unsigned generation = 0;
  std::atomic<bool> ready{false};
};

std::atomic<SpectrumFrame*> spectrumInput{nullptr};

class PsramJsonAllocator : public ArduinoJson::Allocator {
 public:
  void* allocate(size_t size) override { return heap_caps_malloc(size, psramCaps); }
  void deallocate(void* ptr) override { free(ptr); }
  void* reallocate(void* ptr, size_t size) override {
    return heap_caps_realloc(ptr, size, psramCaps);
  }
};

struct MetadataWorkspace {
  uint8_t bytes[headerLimit + metadataLimit + 1];
  PsramJsonAllocator allocator;
  JsonDocument filter{&allocator};

  MetadataWorkspace() {
    filter["title"] = true;
    filter["artist"] = true;
  }
};

struct View {
  M5Canvas frame{&M5.Display};
  SpectrumFrame capture;
  SpectrumAnalyzer spectrum;
  MetadataWorkspace* metadata = nullptr;
  unsigned station = ~0u;
  unsigned stationGeneration = 0;
  uint32_t nextPoll = 0;
  uint32_t deferredDelay = 1000;
  uint32_t lastSpectrumFrame = 0;
  uint32_t nextSpectrumMeasure = 0;
  uint32_t lastPcm = 0;
  int heights[bandCount] = {};
  SpectrumBar bars[bandCount];
  char title[512] = {};
  char artist[512] = {};
  bool hasMetadata = false;
  bool visible = false;
};

bool allocateSprite(M5Canvas& sprite, int width, int height) {
  if (sprite.getBuffer()) return true;
  // setBuffer borrows this display-task-lifetime storage. No internal fallback.
  void* pixels = heap_caps_malloc(width * height * sizeof(uint16_t) + 4, psramCaps);
  if (!pixels) return false;
  sprite.setColorDepth(16);
  sprite.setBuffer(pixels, width, height, 16);
  return true;
}

bool due(uint32_t now, uint32_t target) {
  return int32_t(now - target) >= 0;
}

void logFetch(const char* operation, const char* result, size_t bytes, uint32_t started) {
  Serial.printf("[NOW] %s %s bytes=%u ms=%u internal=%u largest=%u min=%u psram=%u stack_free=%u\n",
                operation, result, unsigned(bytes), unsigned(millis() - started),
                unsigned(heap_caps_get_free_size(internalCaps)),
                unsigned(heap_caps_get_largest_free_block(internalCaps)),
                unsigned(heap_caps_get_minimum_free_size(internalCaps)),
                unsigned(heap_caps_get_free_size(psramCaps)),
                unsigned(uxTaskGetStackHighWaterMark(nullptr)));
}

struct MetadataGate {
  const char* reason;
  const char* phase;
  unsigned heap;
  unsigned heapRequired;
  unsigned largest;
  unsigned largestRequired;
  MetadataPlaybackGate playback;
};

bool metadataAllowed(const NowPlayingRequest& request, bool opening,
                     const char* phase, MetadataGate& gate) {
  // This bounded metadata connection has no WiFiClient buffers or control blocks.
  gate.phase = phase;
  gate.heap = heap_caps_get_free_size(internalCaps);
  gate.heapRequired = opening ? 5632u : 4608u;
  gate.largest = heap_caps_get_largest_free_block(internalCaps);
  gate.largestRequired = opening ? 2048u : 1536u;
  gate.playback = request.playbackGate(request.station, opening);
  if (!request.current()) gate.reason = "page-changed";
  else if (gate.heap < gate.heapRequired) gate.reason = "internal-heap";
  else if (gate.largest < gate.largestRequired) gate.reason = "largest-internal-block";
  else gate.reason = gate.playback.reason;
  return gate.reason == nullptr;
}

struct Response {
  Response(const uint8_t* body = nullptr, size_t size = 0, const char* result = "invalid-response")
      : body(body), size(size), result(result) {}
  const uint8_t* body;
  size_t size;
  const char* result;
};

struct SocketHeapTrace {
  bool attempted = false;
  unsigned before = 0;
  unsigned afterSocket = 0;
  unsigned afterConnect = 0;
  unsigned beforeClose = 0;
  unsigned afterClose = 0;
  unsigned minBefore = 0;
  unsigned minAfter = 0;
};

struct MetadataSocket {
  SocketHeapTrace& heap;
  int fd;

  explicit MetadataSocket(SocketHeapTrace& trace) : heap(trace), fd(-1) {
    heap.attempted = true;
    heap.before = heap_caps_get_free_size(internalCaps);
    heap.minBefore = heap_caps_get_minimum_free_size(internalCaps);
    fd = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    heap.afterSocket = heap_caps_get_free_size(internalCaps);
  }

  ~MetadataSocket() {
    heap.beforeClose = heap_caps_get_free_size(internalCaps);
    if (fd >= 0) ::close(fd);
    heap.afterClose = heap_caps_get_free_size(internalCaps);
    heap.minAfter = heap_caps_get_minimum_free_size(internalCaps);
  }
};

Response fetchMetadata(const NowPlayingRequest& request, uint8_t* buffer, size_t requestLength,
                       MetadataGate& gate, SocketHeapTrace& trace) {
  if (!metadataAllowed(request, true, "open", gate)) return {};
  const uint32_t started = millis();
  MetadataSocket socket(trace);
  const int fd = socket.fd;
  if (fd < 0 || ::fcntl(fd, F_SETFL, O_NONBLOCK) != 0) return {nullptr, 0, "socket-failed"};
  if (!metadataAllowed(request, false, "connect", gate)) return {};
  const sockaddr_in peer = metadataServer(8088);
  if (::connect(fd, reinterpret_cast<const sockaddr*>(&peer), sizeof(peer)) != 0) {
    if (errno != EINPROGRESS) return {nullptr, 0, "connect-failed"};
    fd_set writable;
    FD_ZERO(&writable);
    FD_SET(fd, &writable);
    timeval timeout{0, 150000};
    const int selected = ::select(fd + 1, nullptr, &writable, nullptr, &timeout);
    int error = 0;
    socklen_t size = sizeof(error);
    if (selected <= 0 || ::getsockopt(fd, SOL_SOCKET, SO_ERROR, &error, &size) != 0 || error) {
      return {nullptr, 0, selected == 0 ? "connect-timeout" : "connect-failed"};
    }
  }
  trace.afterConnect = heap_caps_get_free_size(internalCaps);
  if (!metadataAllowed(request, false, "send", gate)) return {};
  // lwIP copies the request on send. Reuse the same PSRAM storage for receive.
  if (::send(fd, buffer, requestLength, MSG_DONTWAIT) != int(requestLength)) {
    return {nullptr, 0, "send-failed"};
  }

  size_t received = 0, headerSize = 0, contentSize = 0;
  while (millis() - started < 500u) {
    if (!metadataAllowed(request, false, "receive", gate)) return {};
    const size_t left = headerSize ? headerSize + contentSize - received
                                   : headerLimit - received;
    if (!left) return {nullptr, 0, "invalid-response"};
    const int count = ::recv(fd, buffer + received, std::min(left, size_t(512)),
                             MSG_DONTWAIT);
    if (count <= 0) {
      if (count == 0 || (errno != EAGAIN && errno != EWOULDBLOCK)) break;
      delay(2);
      continue;
    }
    received += count;
    if (!headerSize) {
      buffer[received] = '\0';
      char* header = reinterpret_cast<char*>(buffer);
      char* end = strstr(header, "\r\n\r\n");
      if (end) {
        headerSize = end - header + 4;
        *end = '\0';
        if (headerSize < 16 || strncmp(header, "HTTP/1.", 7) ||
            strncmp(header + 8, " 200 ", 5)) return {nullptr, 0, "http-status"};
        for (char* line = strstr(header, "\r\n"); line; line = strstr(line, "\r\n")) {
          line += 2;
          if (!strncasecmp(line, "Transfer-Encoding:", 18)) return {};
          if (strncasecmp(line, "Content-Length:", 15)) continue;
          char* after = nullptr;
          const unsigned long size = strtoul(line + 15, &after, 10);
          if (contentSize || !size || size > metadataLimit || (*after && *after != '\r')) return {};
          contentSize = size;
        }
        if (!contentSize || received > headerSize + contentSize) return {};
      }
    }
    if (headerSize && received == headerSize + contentSize) {
      return {buffer + headerSize, contentSize, "received"};
    }
    delay(2);
  }
  return {nullptr, 0, "incomplete"};
}

class MixedFont : public lgfx::IFont {
 public:
  MixedFont() = default;

  MixedFont(const uint8_t* data, size_t size) : interData(data, size) {
    // VLW indexes use PSRAM. Keep an ample contiguous reserve so the driver
    // does not need its internal-heap fallback while audio is playing.
    if (heap_caps_get_largest_free_block(psramCaps) >= 16 * 1024) {
      interLoaded = inter.loadFont(&interData);
      if (!interLoaded) inter.unloadFont();
    }
  }

  void getDefaultMetric(lgfx::FontMetrics* metrics) const override {
    fonts::efontTW_16.getDefaultMetric(metrics);
    if (interLoaded) {
      lgfx::FontMetrics latin{};
      inter.getDefaultMetric(&latin);
      const int descent = std::max(latin.height - latin.baseline, metrics->height - metrics->baseline);
      metrics->baseline = std::max(latin.baseline, metrics->baseline);
      metrics->height = metrics->y_advance = metrics->baseline + descent;
    }
    metrics->y_offset = 0;
  }

  bool updateFontMetric(lgfx::FontMetrics* metrics, uint16_t code) const override {
    select(metrics, code);
    return true;
  }

  size_t drawChar(lgfx::LGFXBase* gfx, int32_t x, int32_t y, uint16_t code,
                  const lgfx::TextStyle* style, lgfx::FontMetrics* metrics, int32_t& filled) const override {
    const auto& font = select(metrics, code);
    lgfx::FontMetrics glyph{};
    font.getDefaultMetric(&glyph);
    font.updateFontMetric(&glyph, code);
    const int top = y + metrics->baseline - glyph.baseline - glyph.y_offset;
    return font.drawChar(gfx, x, top, code, style, &glyph, filled);
  }

 private:
  const lgfx::IFont& select(lgfx::FontMetrics* metrics, uint16_t& code) const {
    if (interLoaded && inter.updateFontMetric(metrics, code)) return inter;
    if (fonts::efontTW_16.updateFontMetric(metrics, code)) return fonts::efontTW_16;
    if (fonts::efontCN_16.updateFontMetric(metrics, code)) return fonts::efontCN_16;
    code = '?';
    if (interLoaded && inter.updateFontMetric(metrics, code)) return inter;
    fonts::efontTW_16.updateFontMetric(metrics, code);
    return fonts::efontTW_16;
  }
  lgfx::PointerWrapper interData;
  lgfx::VLWfont inter{};
  bool interLoaded = false;
};

struct MetadataFonts {
  MixedFont station{inter16, sizeof(inter16)};
  MixedFont song{inter13, sizeof(inter13)};
};

void nextGlyph(const char*& text, char (&glyph)[5]) {
  const auto first = uint8_t(*text);
  const unsigned bytes = first < 0x80 ? 1 : first < 0xc2 || first > 0xf4 ? 0 :
                         first < 0xe0 ? 2 : first < 0xf0 ? 3 : 4;
  uint32_t code = first & (0xffu >> (bytes <= 1 ? 0 : bytes + 1));
  unsigned length = 1;
  while (length < bytes && (uint8_t(text[length]) & 0xc0) == 0x80) {
    code = (code << 6) | (uint8_t(text[length++]) & 0x3f);
  }
  if (length != bytes || (bytes == 3 && code < 0x800) || (code >= 0xd800 && code <= 0xdfff) ||
      bytes == 4) {
    glyph[0] = '?';
  } else if (code < 0x20 || code == 0x7f) {
    glyph[0] = ' ';
  } else {
    memcpy(glyph, text, length);
  }
  text += length;
}

const char* drawLine(M5Canvas& canvas, const lgfx::IFont& font, const char* text, int x, int y,
                     uint16_t color, bool wrap = false) {
  canvas.setTextDatum(top_left);
  canvas.setTextSize(1);
  canvas.setTextColor(color);
  canvas.setAttribute(lgfx::utf8_switch, 1);
  char line[192] = {};
  size_t used = 0;
  int width = 0;
  while (*text) {
    const char* next = text;
    char glyph[5] = {};
    nextGlyph(next, glyph);
    const size_t size = strlen(glyph);
    const int glyphWidth = canvas.textWidth(glyph, &font);
    if (width + glyphWidth > metadataWidth || used + size + 4 > sizeof(line)) break;
    memcpy(line + used, glyph, size);
    used += size;
    width += glyphWidth;
    text = next;
  }
  if (*text && !wrap) {
    memcpy(line + used, "...", 4);
    while (used && canvas.textWidth(line, &font) > metadataWidth) {
      do { --used; } while (used && (uint8_t(line[used]) & 0xc0) == 0x80);
      memcpy(line + used, "...", 4);
    }
  }
  canvas.drawString(line, x, y, &font);
  while (*text == ' ') ++text;
  return text;
}

void pushRegion(View& view, const NowPlayingRequest& request, int x, int y, int width, int height) {
  if (!request.current()) return;
  auto& display = M5.Display;
  const int bottom = y + height;
  // Bound each LCD transaction and yield to the audio network task on core 0.
  for (; y < bottom && request.current(); y += 32) {
    display.setClipRect(x, y, width, std::min(32, bottom - y));
    view.frame.pushSprite(0, 0);
    display.waitDMA();
    delay(1);
  }
  display.clearClipRect();
}

void drawMetadata(View& view, const char* stationName) {
  static const MetadataFonts* fonts = []() -> MetadataFonts* {
    void* storage = heap_caps_malloc(sizeof(MetadataFonts), psramCaps);
    return storage ? new (storage) MetadataFonts : nullptr;
  }();
  static const MixedFont fallback{};
  const auto& stationFont = fonts ? fonts->station : fallback;
  const auto& songFont = fonts ? fonts->song : fallback;
  view.frame.setClipRect(metadataLeft, metadataTop, screenWidth - metadataLeft,
                         metadataBottom - metadataTop);
  view.frame.fillRect(metadataLeft, metadataTop, screenWidth - metadataLeft,
                      metadataBottom - metadataTop, background);
  const char* rest = drawLine(view.frame, stationFont, stationName, metadataLeft, 40, TFT_WHITE, true);
  if (*rest) drawLine(view.frame, stationFont, rest, metadataLeft, 59, TFT_WHITE);
  if (view.hasMetadata) {
    if (*view.title) drawLine(view.frame, songFont, view.title, metadataLeft, 79, TFT_WHITE);
    if (*view.artist) drawLine(view.frame, songFont, view.artist, metadataLeft, 100, TFT_LIGHTGREY);
  }
  view.frame.clearClipRect();
}

void drawSpectrum(View& view) {
  view.frame.fillRect(spectrumLeft, spectrumTop, spectrumWidth, spectrumHeight, background);
  for (int i = 0; i < bandCount; ++i) {
    const int height = view.heights[i];
    if (height) view.frame.fillRect(spectrumLeft + i * 37, spectrumTop + spectrumHeight - height,
                                    29, height, blue);
  }
}

void drawArtwork(View& view, M5Canvas* logo) {
  view.frame.fillRect(artworkLeft, artworkTop, artworkSide, artworkSide, background);
  view.frame.fillRoundRect(artworkLeft, artworkTop, artworkSide, artworkSide, 8, panelColor);
  if (logo) {
    const float scale = float(artworkSide) / logo->width();
    view.frame.setClipRect(artworkLeft, artworkTop, artworkSide, artworkSide);
    logo->pushRotateZoom(&view.frame, artworkLeft + artworkSide / 2,
                         artworkTop + artworkSide / 2, 0, scale, scale);
    view.frame.clearClipRect();
  } else {
    const int x = artworkLeft + artworkSide / 2;
    const int y = artworkTop + artworkSide / 2;
    view.frame.drawCircle(x, y, 34, 0x6473);
    view.frame.drawCircle(x, y, 13, blue);
    view.frame.fillCircle(x, y, 3, TFT_WHITE);
  }
}

void render(View& view, const NowPlayingRequest& request, const char* stationName, M5Canvas* logo) {
  if (!request.current()) return;
  view.frame.fillScreen(background);
  drawArtwork(view, logo);
  drawMetadata(view, stationName);
  drawSpectrum(view);
  pushRegion(view, request, 0, 0, screenWidth, screenHeight);
}

void serviceSpectrum(View& view, const NowPlayingRequest& request, bool redraw) {
  const uint32_t now = millis();
  // The worker waits on RTOS ticks while millis() is a separate clock.
  if (!request.current() || (!redraw && now - view.lastSpectrumFrame < spectrumFrameInterval - 1)) return;
  view.lastSpectrumFrame = now;
  if (due(now, view.nextSpectrumMeasure)) {
    auto& capture = view.capture;
    if (capture.ready.load(std::memory_order_acquire)) {
      const unsigned rate = capture.rate;
      const bool currentFrame = capture.generation == request.generation;
      if (currentFrame) view.spectrum.load(capture.mono);
      capture.count = 0;
      capture.ready.store(false, std::memory_order_release);
      if (currentFrame) {
        float targets[bandCount];
        view.lastPcm = now;
        view.nextSpectrumMeasure += spectrumMeasureInterval;
        if (due(now, view.nextSpectrumMeasure)) view.nextSpectrumMeasure = now + spectrumMeasureInterval;
        view.spectrum.measure(rate, targets);
        for (int band = 0; band < bandCount; ++band) {
          view.bars[band].retarget(spectrumDisplayTarget(targets[band]), now);
        }
      }
    } else if (now - view.lastPcm >= 2 * spectrumMeasureInterval) {
      for (auto& bar : view.bars) bar.retarget(0, now);
    }
  }

  int heights[bandCount];
  for (int band = 0; band < bandCount; ++band) {
    heights[band] = int(view.bars[band].level(now) * spectrumHeight + 0.5f);
  }
  if (!request.current() || memcmp(heights, view.heights, sizeof(heights)) == 0) return;
  if (redraw) {
    memcpy(view.heights, heights, sizeof(heights));
    return;
  }

  // Keep the backing sprite in sync. Each LCD operation fills only the band
  // strip that changed height, using a solid color and no transfer buffer.
  auto& display = M5.Display;
  display.startWrite();
  for (int band = 0; band < bandCount && request.current(); ++band) {
    const auto strip = spectrumChangedStrip(spectrumBaseline, view.heights[band], heights[band]);
    if (!strip.height) continue;
    const int x = spectrumLeft + band * 37;
    const uint16_t color = strip.grow ? blue : background;
    view.frame.fillRect(x, strip.y, 29, strip.height, color);
    display.fillRect(x, strip.y, 29, strip.height, color);
    view.heights[band] = heights[band];
  }
  display.endWrite();
}

bool setText(char (&text)[512], const char* value) {
  if (!strncmp(text, value, sizeof(text) - 1)) return false;
  strlcpy(text, value, sizeof(text));
  return true;
}

void pollMetadata(View& view, const NowPlayingRequest& request, const char* streamUrl,
                  const char* stationName) {
  const uint32_t started = millis();
  view.nextPoll = started + 6000;
  const char* originalPath = streamUrl + sizeof(serverPrefix) - 1;
  const char* stream = strstr(originalPath, "/stream?");
  if (!stream || stream - originalPath + 4 >= 512) return;
  auto& workspace = *view.metadata;
  const int requestLength = snprintf(reinterpret_cast<char*>(workspace.bytes), requestLimit,
      "GET %.*s/now HTTP/1.0\r\nHost: %s\r\nAccept: application/json\r\nConnection: close\r\n\r\n",
      int(stream - originalPath), originalPath, serverHost);
  if (requestLength <= 0 || requestLength >= int(requestLimit)) return;
  MetadataGate gate{};
  SocketHeapTrace trace;
  const Response response = fetchMetadata(request, workspace.bytes, size_t(requestLength), gate, trace);
  if (trace.attempted) {
    Serial.printf("[NOW] metadata tcp station=%u heap_before=%u socket=%u connected=%u "
                  "before_close=%u closed=%u min_before=%u min_after=%u\n",
                  request.station, trace.before, trace.afterSocket, trace.afterConnect,
                  trace.beforeClose, trace.afterClose, trace.minBefore, trace.minAfter);
  }
  if (!response.body) {
    if (gate.reason) {
      view.nextPoll = millis() + view.deferredDelay;
      view.deferredDelay = std::min(3000u, view.deferredDelay + 500u);
      Serial.printf("[NOW] metadata deferred station=%u phase=%s reason=%s "
                    "heap=%u/%u largest=%u/%u compressed=%u/%u pcm=%u/%u rssi=%d (actual/required bytes)\n",
                    request.station, gate.phase, gate.reason,
                    gate.heap, gate.heapRequired, gate.largest, gate.largestRequired,
                    gate.playback.compressed, gate.playback.compressedRequired,
                    gate.playback.pcm, gate.playback.pcmRequired, gate.playback.rssi);
    } else if (request.current()) {
      logFetch("metadata", response.result, 0, started);
    }
    return;
  }
  view.deferredDelay = 1000;
  if (!request.current()) return;

  JsonDocument metadata(&workspace.allocator);
  const auto error = deserializeJson(metadata, response.body, response.size,
                                     DeserializationOption::Filter(workspace.filter));
  if (error || (!metadata["title"].is<const char*>() && !metadata["artist"].is<const char*>())) {
    logFetch("metadata", error ? error.c_str() : "missing-fields", response.size, started);
    return;
  }
  const bool titleChanged = setText(view.title, metadata["title"] | "");
  const bool artistChanged = setText(view.artist, metadata["artist"] | "");
  if (!view.hasMetadata || titleChanged || artistChanged) {
    view.hasMetadata = true;
    logFetch("metadata", "updated", response.size, started);
    drawMetadata(view, stationName);
    pushRegion(view, request, metadataLeft, metadataTop, screenWidth - metadataLeft,
               metadataBottom - metadataTop);
  }
}

#if AWC_UDP_METADATA
enum class ArtworkStage { Idle, Lookup, Read, Download, Verify, Decode, Save, Write, Commit };
constexpr int thumbnailSide = 160;
constexpr unsigned artworkHeap = 5632;
constexpr unsigned artworkWriteHeap = 8192;
constexpr unsigned artworkLargest = 2048;
constexpr char pendingArtwork[] = "/sd/station-logos/udp-art.tmp";

struct Artwork {
  udpArtwork::Image image;
  M5Canvas thumbnail{&M5.Display};
  alignas(4) uint8_t jpegPool[3900];
  ArtworkStage stage = ArtworkStage::Idle;
  char path[64] = {};
  int file = -1;
  bool visible = false;
  bool fromCache = false;
  bool discardFile = false;
  bool hasTrack = false;
  uint32_t track = 0;
  uint32_t lastCredit = 0;
  uint32_t lastLog = 0;
  unsigned attempts = 0;
  size_t offset = 0;
  uint32_t crc = 0;
  unsigned heapBefore = 0;
  unsigned heapLowest = 0;
  unsigned accepted = 0;
  unsigned rejected = 0;
  unsigned retransmitted = 0;
};

Artwork* artwork = nullptr;

struct JpegInput {
  const uint8_t* data;
  size_t remaining;
  M5Canvas& sprite;
};

uint32_t readArtworkJpeg(void* context, uint8_t* dest, uint32_t size) {
  auto& input = *static_cast<JpegInput*>(context);
  size = std::min(size_t(size), input.remaining);
  if (dest) memcpy(dest, input.data, size);
  input.data += size;
  input.remaining -= size;
  return size;
}

uint32_t drawArtworkJpeg(void* context, void* bitmap, JRECT* bounds) {
  auto& input = *static_cast<JpegInput*>(context);
  input.sprite.pushImage(bounds->left, bounds->top, bounds->right - bounds->left + 1,
                         bounds->bottom - bounds->top + 1, static_cast<lgfx::bgr888_t*>(bitmap));
  return 1;
}

bool decodeArtwork(Artwork& art) {
  const auto& image = art.image;
  if (image.size < 4 || image.bytes[0] != 0xff || image.bytes[1] != 0xd8 ||
      image.bytes[image.size - 2] != 0xff || image.bytes[image.size - 1] != 0xd9) return false;
  JpegInput input{image.bytes, image.size, art.thumbnail};
  lgfxJdec decoder{};
  return lgfx_jd_prepare(&decoder, readArtworkJpeg, art.jpegPool, sizeof(art.jpegPool), &input) == JDR_OK &&
         decoder.width == thumbnailSide && decoder.height == thumbnailSide &&
         lgfx_jd_decomp(&decoder, drawArtworkJpeg, 0) == JDR_OK;
}

void logArtwork(const Artwork& art, const char* result) {
  Serial.printf("[ART UDP] %s bytes=%u chunks=%u rejected=%u retries=%u heap_before=%u heap_sample_low=%u "
                "heap_now=%u largest=%u heap_boot_min=%u\n", result, unsigned(art.image.size),
                art.accepted, art.rejected, art.retransmitted, art.heapBefore, art.heapLowest,
                unsigned(heap_caps_get_free_size(internalCaps)), unsigned(heap_caps_get_largest_free_block(internalCaps)),
                unsigned(heap_caps_get_minimum_free_size(internalCaps)));
}

void selectArtwork(const uint8_t* id, uint32_t track) {
  if (!artwork) return;
  auto& art = *artwork;
  const uint8_t empty[udpArtwork::idSize] = {};
  if (!id) id = empty;
  if (art.hasTrack && art.track == track && !memcmp(id, art.image.id, sizeof(empty))) return;
  if (art.stage != ArtworkStage::Idle) logArtwork(art, "cancelled");
  art.hasTrack = true;
  art.track = track;
  art.visible = false;
  art.discardFile = art.file >= 0;
  art.image.reset(id, art.image.nonce + 1);
  art.heapBefore = art.heapLowest = 0;
  art.accepted = art.rejected = art.retransmitted = art.attempts = 0;
  art.offset = 0;
  art.crc = 0;
  art.fromCache = false;
  art.stage = ArtworkStage::Idle;
  if (!memcmp(id, empty, sizeof(empty))) return;
  constexpr char hex[] = "0123456789abcdef";
  constexpr char prefix[] = "/sd/station-logos/u";
  memcpy(art.path, prefix, sizeof(prefix) - 1);
  char* out = art.path + sizeof(prefix) - 1;
  for (size_t i = 0; i < sizeof(empty); ++i) {
    *out++ = hex[id[i] >> 4];
    *out++ = hex[id[i] & 15];
  }
  memcpy(out, ".bin", 5);
  art.stage = ArtworkStage::Lookup;
}

// Artwork grants one packet at a time. SD uses the existing mount on the display
// task. POSIX descriptors avoid stdio buffers and hold no SPI transaction between calls.
void serviceArtwork(const NowPlayingRequest& request, int socket, uint32_t token, uint8_t* packet) {
  if (!artwork || !request.current()) return;
  auto& art = *artwork;
  if (art.stage == ArtworkStage::Idle && !art.discardFile) return;
  const uint32_t now = millis();
  const bool saving = art.stage == ArtworkStage::Save || art.stage == ArtworkStage::Write ||
                      art.stage == ArtworkStage::Commit || art.discardFile;
  const auto playback = request.playbackGate(request.station, false);
  const unsigned heap = heap_caps_get_free_size(internalCaps);
  const unsigned largest = heap_caps_get_largest_free_block(internalCaps);
  const unsigned required = saving ? artworkWriteHeap : artworkHeap;
  if (art.heapBefore) art.heapLowest = std::min(art.heapLowest, heap);
  const char* reason = heap < required ? "heap" : largest < artworkLargest ? "largest-block" : playback.reason;
  if (!reason && playback.compressed < 24576) reason = "compressed-reserve";
  if (!reason && playback.pcm < 3072) reason = "pcm-reserve";
  if (reason) {
    if (now - art.lastLog >= 5000) {
      Serial.printf("[ART UDP] paused=%s stage=%u heap=%u/%u largest=%u/%u compressed=%u/24576 pcm=%u/3072 min=%u\n",
                    reason, unsigned(art.stage), heap, required, largest, artworkLargest, playback.compressed,
                    playback.pcm, unsigned(heap_caps_get_minimum_free_size(internalCaps)));
      art.lastLog = now;
    }
    return;
  }
  if (!art.heapBefore && art.stage != ArtworkStage::Idle) {
    art.heapBefore = art.heapLowest = heap;
    logArtwork(art, "begin");
  }
  if (art.discardFile) {
    ::close(art.file);
    art.file = -1;
    art.discardFile = false;
    return;
  }
  auto& image = art.image;
  uint8_t header[4];
  switch (art.stage) {
    case ArtworkStage::Idle:
      break;
    case ArtworkStage::Lookup: {
      if (!displayCacheReady()) {
        art.stage = ArtworkStage::Download;
        break;
      }
      art.file = ::open(art.path, O_RDONLY);
      if (art.file < 0) {
        art.stage = errno == ENOENT ? ArtworkStage::Download : ArtworkStage::Idle;
        logArtwork(art, art.stage == ArtworkStage::Download ? "cache-miss" : "cache-open-failed");
        break;
      }
      struct stat info{};
      if (::fstat(art.file, &info) == 0 && info.st_size >= 8 &&
          info.st_size <= static_cast<off_t>(udpArtwork::limit + sizeof(header)) &&
          ::read(art.file, header, sizeof(header)) == sizeof(header)) {
        image.size = info.st_size - sizeof(header);
        image.crc = metadataUdp::read32(header);
        art.fromCache = true;
        art.stage = ArtworkStage::Read;
      } else {
        ::close(art.file);
        art.file = -1;
        art.stage = ArtworkStage::Download;
        logArtwork(art, "cache-invalid");
      }
      break;
    }
    case ArtworkStage::Read: {
      const size_t size = std::min(udpArtwork::chunkSize, image.size - art.offset);
      if (::read(art.file, image.bytes + art.offset, size) == static_cast<ssize_t>(size)) {
        art.offset += size;
        if (art.offset != image.size) break;
        art.offset = 0;
        art.stage = ArtworkStage::Verify;
      } else {
        art.stage = ArtworkStage::Idle;
        logArtwork(art, "cache-read-failed");
      }
      ::close(art.file);
      art.file = -1;
      break;
    }
    case ArtworkStage::Download: {
      const unsigned index = image.missing();
      if (index == udpArtwork::maxChunks) {
        art.stage = ArtworkStage::Verify;
        break;
      }
      if (now - art.lastCredit < (art.attempts ? 650u : 250u)) break;
      if (art.attempts >= 8) {
        art.stage = ArtworkStage::Idle;
        logArtwork(art, "timed-out");
        break;
      }
      memcpy(packet, "AWR1", 4);
      metadataUdp::write32(packet + 4, token);
      memcpy(packet + 8, image.id, udpArtwork::idSize);
      metadataUdp::write32(packet + 24, image.nonce);
      packet[28] = index;
      if (art.attempts) ++art.retransmitted;
      ++art.attempts;
      art.lastCredit = now;
      ::send(socket, packet, udpArtwork::requestSize, MSG_DONTWAIT);
      break;
    }
    case ArtworkStage::Verify: {
      const size_t size = std::min(udpArtwork::chunkSize, image.size - art.offset);
      art.crc = udpArtwork::crc32(art.crc, image.bytes + art.offset, size);
      art.offset += size;
      if (art.offset != image.size) break;
      art.stage = art.crc == image.crc ? ArtworkStage::Decode : ArtworkStage::Idle;
      if (art.stage == ArtworkStage::Decode) break;
      logArtwork(art, "crc-failed");
      if (art.fromCache) {
        image.size = image.crc = 0;
        art.fromCache = false;
        art.offset = art.crc = 0;
        art.stage = ArtworkStage::Download;
      }
      break;
    }
    case ArtworkStage::Decode: {
      const uint32_t started = millis();
      art.visible = decodeArtwork(art) && request.currentStation();
      art.offset = 0;
      art.stage = art.visible && !art.fromCache ? ArtworkStage::Save : ArtworkStage::Idle;
      logArtwork(art, art.visible ? (art.fromCache ? "cache-hit" : "verified") : "jpeg-rejected");
      Serial.printf("[ART UDP] jpeg_ms=%u\n", unsigned(millis() - started));
      break;
    }
    case ArtworkStage::Save:
      art.stage = ArtworkStage::Idle;
      if (displayCacheReady()) art.file = ::open(pendingArtwork, O_WRONLY | O_CREAT | O_TRUNC, 0666);
      if (art.file < 0) break;
      metadataUdp::write32(header, image.crc);
      if (::write(art.file, header, sizeof(header)) == sizeof(header)) {
        art.stage = ArtworkStage::Write;
      } else {
        ::close(art.file);
        art.file = -1;
        logArtwork(art, "cache-write-failed");
      }
      break;
    case ArtworkStage::Write: {
      const size_t size = std::min(udpArtwork::chunkSize, image.size - art.offset);
      if (::write(art.file, image.bytes + art.offset, size) == static_cast<ssize_t>(size)) {
        art.offset += size;
        if (art.offset != image.size) break;
        art.stage = ArtworkStage::Commit;
      } else {
        art.stage = ArtworkStage::Idle;
        logArtwork(art, "cache-write-failed");
      }
      if (::close(art.file) != 0) art.stage = ArtworkStage::Idle;
      art.file = -1;
      break;
    }
    case ArtworkStage::Commit:
      // FatFS rename may require the invalid previous cache entry to be removed.
      ::unlink(art.path);
      logArtwork(art, ::rename(pendingArtwork, art.path) == 0 ? "cached" : "cache-rename-failed");
      art.stage = ArtworkStage::Idle;
      break;
  }
}

struct UdpMetadata {
  static constexpr size_t packetCapacity = metadataUdp::packetLimit > udpArtwork::packetLimit
      ? metadataUdp::packetLimit : udpArtwork::packetLimit;
  uint8_t bytes[packetCapacity + 1];
  int fd = -1;
  unsigned stationGeneration = 0;
  unsigned station = 0;
  uint32_t token = 0;
  uint32_t sequence = 0;
  uint32_t nextSend = 0;
  uint32_t lastReceived = 0;
  uint32_t lastLog = 0;
  unsigned sent = 0, received = 0, missed = 0, rejected = 0, socketErrors = 0, heapDeferred = 0;
  bool active = false;
  bool hasSequence = false;
  bool legacyFirst = false;
  bool extended = false;
};

// Created in setup before A2DP and then owned exclusively by the display task.
UdpMetadata* udpMetadata = nullptr;

bool canSendUdpMetadata() {
  // Leave internal heap for the shared Wi-Fi and Bluetooth drivers.
  return heap_caps_get_free_size(internalCaps) >= 2048 &&
         heap_caps_get_largest_free_block(internalCaps) >= 1024;
}

bool updateUdpText(char (&text)[512], const uint8_t* bytes, size_t size) {
  if (strlen(text) == size && memcmp(text, bytes, size) == 0) return false;
  memcpy(text, bytes, size);
  text[size] = '\0';
  return true;
}

bool serviceUdpMetadata(View& view, const NowPlayingRequest& request, const char* stationName) {
  if (!udpMetadata || !request.currentStation()) return false;
  auto& udp = *udpMetadata;
  const uint32_t now = millis();
  if (!udp.active || udp.stationGeneration != request.stationGeneration || udp.station != request.station ||
      (udp.hasSequence && now - udp.lastReceived >= 12000)) {
    ++udp.token;
    udp.stationGeneration = request.stationGeneration;
    udp.station = request.station;
    udp.active = true;
    udp.hasSequence = false;
    udp.legacyFirst = false;
    udp.extended = false;
    udp.nextSend = now;
  }

  if (due(now, udp.nextSend)) {
    const size_t length = strlen(stationName);
    if (!length || length > 127) return false;
    if (canSendUdpMetadata()) {
      const bool offerArtwork = artwork && (udp.hasSequence ? udp.extended : !udp.legacyFirst);
      memcpy(udp.bytes, offerArtwork ? "AWQ2" : "AWQ1", 4);
      metadataUdp::write32(udp.bytes + 4, udp.token);
      memcpy(udp.bytes + 8, stationName, length);
      const int count = ::send(udp.fd, udp.bytes, 8 + length, MSG_DONTWAIT);
      if (count == int(8 + length)) {
        ++udp.sent;
        udp.legacyFirst = !udp.legacyFirst;
      }
      else ++udp.socketErrors;
      udp.nextSend = now + (udp.hasSequence ? 10000 : 2000);
    } else {
      ++udp.heapDeferred;
      udp.nextSend = now + 1000;
    }
  }

  bool redraw = false;
  for (unsigned i = 0; i < 3 && request.currentStation(); ++i) {
    const int count = ::recv(udp.fd, udp.bytes, sizeof(udp.bytes), MSG_DONTWAIT);
    if (count < 0) {
      if (errno != EAGAIN && errno != EWOULDBLOCK) ++udp.socketErrors;
      break;
    }
    if (count >= 4 && !memcmp(udp.bytes, "AWA1", 4)) {
      if (artwork && artwork->stage == ArtworkStage::Download && udp.hasSequence && request.current()) {
        const unsigned missing = artwork->image.missing();
        if (artwork->image.accept(udp.bytes, size_t(count), udp.token)) {
          ++artwork->accepted;
          if (missing != artwork->image.missing()) artwork->attempts = 0;
        } else {
          ++artwork->rejected;
        }
      }
      continue;
    }
    metadataUdp::Packet packet{};
    if (!metadataUdp::decode(udp.bytes, size_t(count), packet) || packet.token != udp.token ||
        (udp.hasSequence && !metadataUdp::newer(packet.sequence, udp.sequence))) {
      ++udp.rejected;
      continue;
    }
    if (udp.hasSequence) udp.missed += packet.sequence - udp.sequence - 1;
    else udp.nextSend = now + 10000;
    udp.hasSequence = true;
    udp.sequence = packet.sequence;
    udp.lastReceived = now;
    ++udp.received;
    const bool titleChanged = updateUdpText(view.title, packet.title, packet.titleSize);
    const bool artistChanged = updateUdpText(view.artist, packet.artist, packet.artistSize);
    if (packet.artwork) {
      udp.extended = true;
      selectArtwork(packet.artwork, packet.track);
    } else if (!udp.extended) {
      selectArtwork(nullptr, 0);
    }
    redraw = redraw || !view.hasMetadata || titleChanged || artistChanged;
    view.hasMetadata = true;
  }
  if (now - udp.lastLog >= 10000) {
    Serial.printf("[NOW UDP] station=%u tx=%u rx=%u gaps=%u rejected=%u socket_errors=%u heap_deferred=%u "
                  "subscribed=%d internal=%u largest=%u min=%u psram=%u\n",
                  request.station + 1, udp.sent, udp.received, udp.missed, udp.rejected,
                  udp.socketErrors, udp.heapDeferred, udp.hasSequence, unsigned(heap_caps_get_free_size(internalCaps)),
                  unsigned(heap_caps_get_largest_free_block(internalCaps)),
                  unsigned(heap_caps_get_minimum_free_size(internalCaps)),
                  unsigned(heap_caps_get_free_size(psramCaps)));
    udp.lastLog = now;
  }
  return redraw;
}
#endif

int16_t readSample(const uint8_t* data) {
  return int16_t(uint16_t(data[0]) | (uint16_t(data[1]) << 8));
}
}  // namespace

void prepareNowPlayingMetadata() {
#if AWC_UDP_METADATA
  const size_t before = heap_caps_get_free_size(internalCaps);
  if (before < 5632 || heap_caps_get_largest_free_block(internalCaps) < 2048) {
    Serial.println("[NOW UDP] boot socket skipped: low internal heap");
    return;
  }
  void* storage = heap_caps_malloc(sizeof(UdpMetadata), psramCaps);
  if (!storage) {
    Serial.println("[NOW UDP] PSRAM allocation failed");
    return;
  }
  auto* udp = new (storage) UdpMetadata;
  udp->fd = ::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
  const sockaddr_in peer = metadataServer(8089);
  if (udp->fd < 0 || ::fcntl(udp->fd, F_SETFL, O_NONBLOCK) != 0 ||
      ::connect(udp->fd, reinterpret_cast<const sockaddr*>(&peer), sizeof(peer)) != 0) {
    const int error = errno;
    if (udp->fd >= 0) ::close(udp->fd);
    udp->~UdpMetadata();
    free(storage);
    Serial.printf("[NOW UDP] boot socket failed errno=%d\n", error);
    return;
  }
  udp->token = esp_random();
  udpMetadata = udp;
  void* artStorage = heap_caps_malloc(sizeof(Artwork), psramCaps);
  if (artStorage) {
    auto* art = new (artStorage) Artwork;
    if (allocateSprite(art->thumbnail, thumbnailSide, thumbnailSide)) {
      art->image.nonce = esp_random();
      artwork = art;
    } else {
      art->~Artwork();
      free(artStorage);
    }
  }
  Serial.printf("[ART UDP] workspace=%d compressed_capacity=%u psram=%u\n", artwork != nullptr,
                unsigned(udpArtwork::limit), unsigned(heap_caps_get_free_size(psramCaps)));
  Serial.printf("[NOW UDP] boot socket ready internal_before=%u internal_after=%u min=%u\n",
                unsigned(before), unsigned(heap_caps_get_free_size(internalCaps)),
                unsigned(heap_caps_get_minimum_free_size(internalCaps)));
#endif
}

void captureNowPlayingPcm(const uint8_t* data, size_t bytes, unsigned channels,
                          unsigned rate, unsigned generation) {
  auto* capture = spectrumInput.load(std::memory_order_acquire);
  if (!capture || rate < 22000 || (channels != 1 && channels != 2) ||
      capture->ready.load(std::memory_order_acquire)) return;
  if (capture->generation != generation || capture->rate != rate) {
    capture->generation = generation;
    capture->rate = rate;
    capture->count = 0;
  }
  const unsigned stride = 2 * channels;
  const unsigned count = std::min(unsigned(bytes / stride), SpectrumFrame::samples - capture->count);
  for (unsigned i = 0; i < count; ++i, data += stride) {
    const int left = readSample(data);
    capture->mono[capture->count++] = channels == 2 ? (left + readSample(data + 2)) / 2 : left;
  }
  if (capture->count == SpectrumFrame::samples) capture->ready.store(true, std::memory_order_release);
}

void serviceNowPlaying(const NowPlayingRequest& request, const char* streamUrl,
                       const char* stationName, M5Canvas* logo, bool visible, bool redraw) {
#if !AWC_UDP_METADATA
  if (!visible) return;
#endif
  static View* view = []() -> View* {
    void* storage = heap_caps_malloc(sizeof(View), psramCaps);
    return storage ? new (storage) View : nullptr;
  }();
  if (!view || !request.currentStation()) return;
  spectrumInput.store(&view->capture, std::memory_order_release);
#if AWC_UDP_METADATA
  const bool previouslyHadArtwork = artwork && artwork->visible;
#endif
  if (view->station != request.station || view->stationGeneration != request.stationGeneration) {
    view->station = request.station;
    view->stationGeneration = request.stationGeneration;
    view->title[0] = view->artist[0] = '\0';
    view->hasMetadata = false;
#if AWC_UDP_METADATA
    if (artwork) {
      selectArtwork(nullptr, 0);
      artwork->hasTrack = false;
    }
#endif
    memset(view->heights, 0, sizeof(view->heights));
    for (auto& bar : view->bars) bar.reset(0, millis());
    view->nextPoll = millis();
    view->deferredDelay = 1000;
    redraw = true;
  }
#if AWC_UDP_METADATA
  const bool metadataChanged = serviceUdpMetadata(*view, request, stationName);
#endif
  if (!request.current()) return;
  if (!visible) {
    view->visible = false;
    return;
  }
  if (!allocateSprite(view->frame, screenWidth, screenHeight)) return;
  if (!view->visible || redraw) {
    const uint32_t now = millis();
    // Draw cached levels while the first PCM frame for this page is collected.
    view->lastPcm = now;
    view->nextSpectrumMeasure = now;
    for (int band = 0; band < bandCount; ++band) {
      view->bars[band].reset(float(view->heights[band]) / spectrumHeight, now);
    }
    view->visible = true;
    redraw = true;
  }
  serviceSpectrum(*view, request, redraw);
#if AWC_UDP_METADATA
  if (udpMetadata && udpMetadata->hasSequence && udpMetadata->extended) {
    serviceArtwork(request, udpMetadata->fd, udpMetadata->token, udpMetadata->bytes);
  }
  if (artwork && artwork->visible) logo = &artwork->thumbnail;
#endif
  if (redraw) {
    render(*view, request, stationName, logo);
  } else {
#if AWC_UDP_METADATA
    if (artwork && previouslyHadArtwork != artwork->visible && request.current()) {
      drawArtwork(*view, logo);
      pushRegion(*view, request, artworkLeft, artworkTop, artworkSide, artworkSide);
    }
    if (metadataChanged && request.current()) {
      drawMetadata(*view, stationName);
      pushRegion(*view, request, metadataLeft, metadataTop, screenWidth - metadataLeft,
                 metadataBottom - metadataTop);
    }
#endif
  }
#if !AWC_UDP_METADATA
  if (!request.current() || strncmp(streamUrl, serverPrefix, sizeof(serverPrefix) - 1) ||
      streamUrl[sizeof(serverPrefix) - 1] != '/') return;
  if (due(millis(), view->nextPoll)) {
    if (!view->metadata) {
      void* storage = heap_caps_malloc(sizeof(MetadataWorkspace), psramCaps);
      if (storage) {
        auto* workspace = new (storage) MetadataWorkspace;
        if (!workspace->filter.overflowed()) view->metadata = workspace;
        else {
          workspace->~MetadataWorkspace();
          free(storage);
        }
      }
      if (!view->metadata) {
        view->nextPoll = millis() + 6000;
        Serial.println("[NOW] metadata workspace PSRAM unavailable");
        return;
      }
    }
    pollMetadata(*view, request, streamUrl, stationName);
  }
#endif
}
