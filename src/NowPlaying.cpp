#include "NowPlaying.h"
#include "InterFonts.generated.h"
#include "SpectrumAnalyzer.h"

#include <ArduinoJson.h>
#include <esp_heap_caps.h>
#include <lwip/sockets.h>
#include <algorithm>
#include <cerrno>
#include <cmath>
#include <fcntl.h>
#include <lgfx/v1/misc/DataWrapper.hpp>
#include <new>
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
constexpr uint32_t spectrumInterval = 80;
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
  unsigned generation = 0;
  uint32_t nextPoll = 0;
  uint32_t deferredDelay = 1000;
  uint32_t lastSpectrum = 0;
  uint32_t lastPcm = 0;
  int heights[bandCount] = {};
  float smoothHeights[bandCount] = {};
  char title[512] = {};
  char artist[512] = {};
  bool hasMetadata = false;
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
  sockaddr_in peer{};
  peer.sin_family = AF_INET;
  peer.sin_port = htons(8088);
  peer.sin_addr.s_addr = htonl(0xc0a80808u);  // 192.168.8.8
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

void render(View& view, const NowPlayingRequest& request, const char* stationName, M5Canvas* logo) {
  if (!request.current()) return;
  view.frame.fillScreen(background);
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
  drawMetadata(view, stationName);
  drawSpectrum(view);
  pushRegion(view, request, 0, 0, screenWidth, screenHeight);
}

void serviceSpectrum(View& view, const NowPlayingRequest& request) {
  const uint32_t now = millis();
  const uint32_t elapsed = now - view.lastSpectrum;
  if (!request.current() || elapsed < spectrumInterval) return;
  view.lastSpectrum = now;
  float targets[bandCount] = {};
  auto& capture = view.capture;
  if (capture.ready.load(std::memory_order_acquire)) {
    const unsigned rate = capture.rate;
    const bool currentFrame = capture.generation == request.generation;
    if (currentFrame) view.spectrum.load(capture.mono);
    capture.count = 0;
    capture.ready.store(false, std::memory_order_release);
    if (currentFrame) {
      view.lastPcm = now;
      view.spectrum.measure(rate, targets);
    }
  } else if (now - view.lastPcm < 2 * spectrumInterval) {
    return;
  }
  int heights[bandCount];
  // Constant fall in dB corresponds to an exponential decay in amplitude.
  const float fall = spectrumHeight * std::min<uint32_t>(elapsed, 160) / 360.0f;
  for (int band = 0; band < bandCount; ++band) {
    float& height = view.smoothHeights[band];
    const float target = targets[band] * spectrumHeight;
    height = target >= height ? target : std::max(target, height - fall);
    heights[band] = int(height + 0.5f);
  }
  if (memcmp(heights, view.heights, sizeof(heights)) == 0 || !request.current()) return;
  memcpy(view.heights, heights, sizeof(heights));
  drawSpectrum(view);
  pushRegion(view, request, spectrumLeft, spectrumTop, spectrumWidth, spectrumHeight);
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

int16_t readSample(const uint8_t* data) {
  return int16_t(uint16_t(data[0]) | (uint16_t(data[1]) << 8));
}
}  // namespace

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
                       const char* stationName, M5Canvas* logo, bool redraw) {
  static View* view = []() -> View* {
    void* storage = heap_caps_malloc(sizeof(View), psramCaps);
    return storage ? new (storage) View : nullptr;
  }();
  if (!request.current() || !view || !allocateSprite(view->frame, screenWidth, screenHeight)) return;
  spectrumInput.store(&view->capture, std::memory_order_release);
  if (view->generation != request.generation) {
    view->generation = request.generation;
    view->title[0] = view->artist[0] = '\0';
    view->hasMetadata = false;
    memset(view->heights, 0, sizeof(view->heights));
    memset(view->smoothHeights, 0, sizeof(view->smoothHeights));
    view->nextPoll = millis();
    view->deferredDelay = 1000;
    redraw = true;
  }
  if (redraw) render(*view, request, stationName, logo);
  serviceSpectrum(*view, request);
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
}
