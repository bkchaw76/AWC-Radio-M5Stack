#include "NowPlaying.h"
#include "StationLogo.h"
#include "DisplayTheme.h"
#include "InterFonts.generated.h"
#include "SpectrumAnalyzer.h"
#include "SpectrumDisplay.h"
#include "MetadataUdpPacket.h"
#include "SingaporeMetadata.h"
#include "AlbumArtwork.h"
#include "PeriodicReport.h"
#include "wg/SongHint.h"
#include "BtMenu.h"

#include <ArduinoJson.h>
#include <esp_heap_caps.h>
#include <esp_system.h>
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
constexpr int metadataPanelWidth = screenWidth - metadataLeft;
constexpr int titleY = 79;
constexpr int artistY = 100;
constexpr int songRowHeight = 20;
// The second station line can extend into the first pixels of the title row.
constexpr int stationOverlapHeight = 4;
constexpr size_t metadataRowBytes = metadataPanelWidth * sizeof(uint16_t);
// Keep the original horizontal spectrum geometry.
constexpr int spectrumLeft = 12;
constexpr int spectrumTop = artworkTop + artworkSide;
constexpr int spectrumBaseline = 232;
constexpr int spectrumWidth = 288;
constexpr int spectrumHeight = spectrumBaseline - spectrumTop;
constexpr int bandCount = SpectrumAnalyzer::bandCount;
constexpr uint32_t spectrumMeasureInterval = 80;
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

struct MetadataTiming {
  uint32_t drawUs = 0;
  uint32_t lcdUs = 0;
  uint32_t totalUs = 0;
  unsigned pixels = 0;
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
  bool positionedText = false;
  unsigned btIcon=0;
  uint32_t lastSingaporeLog = 0;
  bool visible = false;
  char paintedTitle[sizeof(title)] = {};
  char paintedArtist[sizeof(artist)] = {};
  uint8_t stationUnderTitle[stationOverlapHeight][metadataRowBytes];
  MetadataTiming pendingTiming;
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

void pushRegion(View& view, const NowPlayingRequest& request, int x, int y, int width, int height,
                MetadataTiming* timing = nullptr) {
  if (!request.current()) return;
  auto& display = M5.Display;
  const int bottom = y + height;
  // Bound each LCD transaction and yield to the audio network task on core 0.
  for (; y < bottom && request.current(); y += 32) {
    const int rows = std::min(32, bottom - y);
    const uint32_t started = timing ? micros() : 0;
    display.setClipRect(x, y, width, rows);
    view.frame.pushSprite(0, 0);
    display.waitDMA();
    if (timing) {
      timing->lcdUs += micros() - started;
      timing->pixels += unsigned(rows * width);
    }
    delay(1);
  }
  display.clearClipRect();
}

const MetadataFonts* metadataFonts() {
  static const MetadataFonts* fonts = []() -> MetadataFonts* {
    void* storage = heap_caps_malloc(sizeof(MetadataFonts), psramCaps);
    return storage ? new (storage) MetadataFonts : nullptr;
  }();
  return fonts;
}

const MixedFont& metadataFont(bool station) {
  static const MixedFont fallback{};
  const auto* fonts = metadataFonts();
  return fonts ? (station ? fonts->station : fonts->song) : fallback;
}

// The backing sprite is a contiguous, unrotated RGB565 buffer. Preserve
// station pixels intersecting the title instead of rasterizing the station again.
void copyStationOverlap(View& view, bool save) {
  auto* pixels = static_cast<uint8_t*>(view.frame.getBuffer());
  for (int i = 0; i < stationOverlapHeight; ++i) {
    auto* row = pixels + ((titleY + i) * screenWidth + metadataLeft) * sizeof(uint16_t);
    if (save) memcpy(view.stationUnderTitle[i], row, metadataRowBytes);
    else memcpy(row, view.stationUnderTitle[i], metadataRowBytes);
  }
}

void drawMetadata(View& view, const char* stationName) {
  const auto& stationFont = metadataFont(true);
  const auto& songFont = metadataFont(false);
  view.frame.setClipRect(metadataLeft, metadataTop, screenWidth - metadataLeft,
                         metadataBottom - metadataTop);
  view.frame.fillRect(metadataLeft, metadataTop, screenWidth - metadataLeft,
                      metadataBottom - metadataTop, displayTheme::colors().bg);
  const char* rest = drawLine(view.frame, stationFont, stationName, metadataLeft, 40, displayTheme::colors().fg, true);
  if (*rest) drawLine(view.frame, stationFont, rest, metadataLeft, 59, displayTheme::colors().fg);
  copyStationOverlap(view, true);
  strlcpy(view.paintedTitle, view.hasMetadata ? view.title : "", sizeof(view.paintedTitle));
  strlcpy(view.paintedArtist, view.hasMetadata ? view.artist : "", sizeof(view.paintedArtist));
  if (*view.paintedTitle) drawLine(view.frame, songFont, view.paintedTitle, metadataLeft, titleY, displayTheme::colors().fg);
  if (*view.paintedArtist) drawLine(view.frame, songFont, view.paintedArtist, metadataLeft, artistY, displayTheme::colors().secondary);
  view.frame.clearClipRect();
}

void drawSpectrum(View& view) {
  view.frame.fillRect(spectrumLeft, spectrumTop, spectrumWidth, spectrumHeight, displayTheme::colors().bg);
  for (int i = 0; i < bandCount; ++i) {
    const int height = view.heights[i];
    if (height) view.frame.fillRect(spectrumLeft + i * 37, spectrumTop + spectrumHeight - height,
                                    29, height, displayTheme::colors().spectrum);
  }
}

void drawArtwork(View& view, StationLogo* stationLogo, M5Canvas* album) {
  if (album) {
    album->pushSprite(&view.frame, artworkLeft, artworkTop);
    return;
  }
  view.frame.fillRoundRect(artworkLeft, artworkTop, artworkSide, artworkSide, 8, displayTheme::colors().panel);
  auto* logo = stationLogo ? stationLogo->image() : nullptr;
  if (logo) {
    const float scale = float(artworkSide) / logo->width();
    view.frame.setClipRect(artworkLeft, artworkTop, artworkSide, artworkSide);
    logo->pushRotateZoom(&view.frame, artworkLeft + artworkSide / 2,
                         artworkTop + artworkSide / 2, 0, scale, scale);
    view.frame.clearClipRect();
  } else {
    const int x = artworkLeft + artworkSide / 2;
    const int y = artworkTop + artworkSide / 2;
    view.frame.drawCircle(x, y, 34, displayTheme::colors().border);
    view.frame.drawCircle(x, y, 13, displayTheme::colors().disc);
    view.frame.fillCircle(x, y, 3, displayTheme::colors().fg);
  }
}

// The status glyph occupies only the unused strip above the metadata.
void bluetoothIcon(View& v,const NowPlayingRequest& request,bool full){
  const unsigned state=radioBt::connected()?2u:radioBt::enabled()?1u:0u;
  if(!full && state==v.btIcon)return;
  v.btIcon=state;
  const auto& colors=displayTheme::colors();
  v.frame.fillRect(290,3,20,22,colors.bg);
  if(state){
    const auto ink=state==2?colors.accent:colors.secondary;
    v.frame.drawLine(299,5,299,22,ink);
    v.frame.drawLine(299,5,305,10,ink);
    v.frame.drawLine(305,10,294,19,ink);
    v.frame.drawLine(294,8,305,17,ink);
    v.frame.drawLine(305,17,299,22,ink);
    if(state==2)v.frame.fillCircle(308,6,1,ink);
  }
  if(!full)pushRegion(v,request,290,3,20,22);
}

void render(View& view, const NowPlayingRequest& request, const char* stationName,
            StationLogo* logo, M5Canvas* album) {
  if (!request.current()) return;
  view.frame.fillScreen(displayTheme::colors().bg);
  drawArtwork(view, logo, album);
  drawMetadata(view, stationName);
  drawSpectrum(view);
  bluetoothIcon(view,request,true);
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
    const uint16_t color = strip.grow ? displayTheme::colors().spectrum : displayTheme::colors().bg;
    view.frame.fillRect(x, strip.y, 29, strip.height, color);
    display.fillRect(x, strip.y, 29, strip.height, color);
    view.heights[band] = heights[band];
  }
  display.endWrite();
}

void repaintSongRow(View& view, const NowPlayingRequest& request, const char* text,
                    int y, uint16_t color, MetadataTiming& timing) {
  const uint32_t started = micros();
  view.frame.setClipRect(metadataLeft, y, metadataPanelWidth, songRowHeight);
  view.frame.fillRect(metadataLeft, y, metadataPanelWidth, songRowHeight, displayTheme::colors().bg);
  if (y == titleY) copyStationOverlap(view, false);
  if (*text) drawLine(view.frame, metadataFont(false), text, metadataLeft, y, color);
  view.frame.clearClipRect();
  timing.drawUs += micros() - started;
  pushRegion(view, request, metadataLeft, y, metadataPanelWidth, songRowHeight, &timing);
}

void repaintMetadata(View& view, const NowPlayingRequest& request) {
  const char* title = view.hasMetadata ? view.title : "";
  const char* artist = view.hasMetadata ? view.artist : "";
  const bool titleChanged = strcmp(title, view.paintedTitle) != 0;
  const bool artistChanged = strcmp(artist, view.paintedArtist) != 0;
  if ((!titleChanged && !artistChanged) || !request.current()) return;

  const uint32_t started = micros();
  MetadataTiming timing;
  if (titleChanged) {
    repaintSongRow(view, request, title, titleY, displayTheme::colors().fg, timing);
    strlcpy(view.paintedTitle, title, sizeof(view.paintedTitle));
  }
  // The first row's transfer and clip are finished. Use the ordinary
  // refresh gate before painting the second row if the spectrum is due.
  if (titleChanged && artistChanged) serviceSpectrum(view, request, false);
  if (artistChanged && request.current()) {
    repaintSongRow(view, request, artist, artistY, displayTheme::colors().secondary, timing);
    strlcpy(view.paintedArtist, artist, sizeof(view.paintedArtist));
  }

  if (request.current()) {
    timing.totalUs = micros() - started;
    view.pendingTiming = timing;
  }
}

void reportMetadataTiming(View& view) {
  auto& timing = view.pendingTiming;
  if (!timing.pixels || Serial.availableForWrite() < 96) return;
  char line[96];
  const int count = snprintf(line, sizeof(line), "[NOW DRAW] rows=%u draw_us=%u lcd_us=%u total_us=%u px=%u\n",
      timing.pixels / (metadataPanelWidth * songRowHeight), unsigned(timing.drawUs),
      unsigned(timing.lcdUs), unsigned(timing.totalUs), timing.pixels);
  if (count > 0 && count < int(sizeof(line)) && Serial.availableForWrite() >= count) {
    Serial.write(reinterpret_cast<const uint8_t*>(line), size_t(count));
    timing.pixels = 0;
  }
}

#if AWC_UDP_METADATA
void reportSingaporeCues(View& view, const NowPlayingRequest& request) {
  if (!request.singaporeMetadata || !request.currentStation()) return;
  const uint32_t now = millis();
  if (now - view.lastSingaporeLog < 3000 || Serial.availableForWrite() < 96) return;
  const auto d = request.singaporeMetadata->diagnostics();
  if (!d.http) return;
  const unsigned uiEmpty = unsigned(!view.title[0]) | (unsigned(!view.artist[0]) << 1);
  char line[128];
  const int n = snprintf(line, sizeof(line),
      "[SG CUES] http=%u/%u g=%u rx=%u q=%u m=%u a=%u d=%u nc=%u bad=%u dup=%u ag=%u e=%u/%u/%u\n",
      unsigned(d.http), unsigned(d.appliedHttp), request.stationGeneration, unsigned(d.received),
      unsigned(d.queued),
      unsigned(d.mapped), unsigned(d.applied), unsigned(d.discarded), unsigned(d.noChange),
      unsigned(d.invalid), unsigned(d.duplicate), unsigned(d.outputState >> 3),
      unsigned(d.receivedEmpty), unsigned(d.outputState & 7), uiEmpty);
  if (n > 0 && n < int(sizeof(line)) && Serial.availableForWrite() >= n) {
    Serial.write(reinterpret_cast<const uint8_t*>(line), size_t(n));
    view.lastSingaporeLog = now;
  }
}
#endif

bool setText(char (&text)[512], const char* value) {
  if (!strncmp(text, value, sizeof(text) - 1)) return false;
  strlcpy(text, value, sizeof(text));
  return true;
}

void pollMetadata(View& view, const NowPlayingRequest& request, const char* streamUrl) {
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
    repaintMetadata(view, request);
  }
}

#if AWC_UDP_METADATA
albumArtwork::Client album;
struct UdpMetadata : wg03::Feed {
  wg03::SongHint hint;
  albumArtwork::Progress flow,published;
  bool updated=false;
  unsigned hintTx=0,feedAt=0,feedGap=0;
  static_assert(wg03::SongHint::limit==SingaporeText::fieldLimit,"use exactly the audible fields");
  uint8_t bytes[artworkUdp::packetLimit+1];
  int fd=-1;
  unsigned path=0,port=0,opens=0,closes=0,subscriptions=0;
  unsigned sent=0,received=0,rejected=0,errors=0,minAac=~0u,sendFailures=0;
  uint32_t nextOpen=0,nextPoll=0,logAt=0,hintLogAt=0;
  bool waiting=false;

  void closePeer() {
    if(fd>=0) {
      if(active && path==wg02::metadataPath()) {
        memcpy(bytes,"AWX1",4);
        metadataUdp::write32(bytes+4,token);
        ::send(fd,bytes,8,MSG_DONTWAIT);
      }
      ::close(fd);fd=-1;++closes;
      waiting=true;nextOpen=millis()+2000; // AWX1 tombstones live for 24 seconds
    }
    hint.pending=0;
    clear();port=path=sendFailures=0;
  }
};

UdpMetadata* udpMetadata=nullptr;
bool networkSuspended=false;
static unsigned viewBytes=0,frameBytes=0;
static DisplayResources sampled{};
static std::atomic_flag sampling=ATOMIC_FLAG_INIT;
static uint32_t sampledAt=0;
void sampleDisplayResources(uint32_t now) {
  if(now-sampledAt<1000 || !udpMetadata) return;
  sampledAt=now;
  const unsigned count=1u+unsigned(viewBytes!=0)+unsigned(frameBytes!=0)+album.allocations_;
  const DisplayResources next{unsigned(sizeof(UdpMetadata)),viewBytes,frameBytes,album.bytes(),
    album.cacheBytes(),count,album.releases_,album.failures_,album.deferrals_,udpMetadata->minAac,
    unsigned(uxTaskGetStackHighWaterMark(nullptr))};
  if(!sampling.test_and_set(std::memory_order_acquire)) {
    sampled=next;
    auto& u=*udpMetadata;
    if(memcmp(&u.published,&u.flow,sizeof(u.flow))){
      u.published=u.flow;
      u.updated=true;
    }
    sampling.clear(std::memory_order_release);
  }
}

bool canSendUdpMetadata() {
  if(radioHealth::paging.load())return false;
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

// Run on the display worker only. Nothing here waits for a handshake,
// socket data, or a second offer. No subscription survives a route change.
void serviceFeed(const NowPlayingRequest& request,const char* name,const View& view) {
  if(!udpMetadata || networkSuspended || !request.currentStation()) return;
  auto& udp=*udpMetadata;
  const uint32_t now=millis();
  if(udp.feedAt && now-udp.feedAt>udp.feedGap)udp.feedGap=now-udp.feedAt;
  udp.feedAt=now;
  sampleDisplayResources(now);
  const unsigned path=wg02::metadataPath();
  if(udp.path!=path && udp.fd>=0) udp.closePeer();
  if(album.transferring()) {
    const auto fill=request.playbackGate(request.station,false).compressed;
    if(fill<udp.minAac) udp.minAac=fill;
  }
  if(uint32_t(now-udp.logAt)>=10000 && Serial.availableForWrite()>=100) {
    udp.logAt=now;
    Serial.printf("[NOW UDP] route=%s port=%u fd=%u/%u sub=%u tx=%u rx=%u gap=%u bad=%u err=%u ui_gap_ms=%u\n",
      !udp.path?"off":udp.path==1?"LAN":"WG",udp.port,udp.opens,udp.closes,udp.subscriptions,
      udp.sent,udp.received,udp.missed,udp.rejected,udp.errors,udp.feedGap);
    udp.feedGap=0;
  }
  if(udp.hint.selected() && uint32_t(now-udp.hintLogAt)>=10000 &&
     uint32_t(now-udp.logAt)>=500 && Serial.availableForWrite()>=80) {
    udp.hintLogAt=now;
    Serial.printf("[SG ART] token=%u fields=%u offer=%u match=%u\n",unsigned(udp.token),udp.hintTx,
        unsigned(udp.ready && artworkUdp::validId(udp.id)),
        unsigned(udp.match(view.title,view.artist,true)!=nullptr));
  }
  if(!path || !*name) return;
  if(udp.fd<0) {
    if(udp.waiting && !due(now,udp.nextOpen)) return;
    udp.waiting=true;udp.nextOpen=now+2500;
    if(heap_caps_get_free_size(internalCaps)<10240 ||
       heap_caps_get_largest_free_block(internalCaps)<4096) return;
    udp.fd=wg02::openMetadata(path,udp.port);
    if(udp.fd<0) {++udp.errors;return;}
    udp.waiting=false;udp.path=path;++udp.opens;
    udp.nextPoll=now;
  }
  const bool artwork=request.artworkEnabled.load();
  const bool positioned=request.singaporeMetadata && view.positionedText;
  if(udp.hint.select(artwork && positioned,view.title,view.artist)) udp.clear();
  if(udp.select(request.stationGeneration,request.station,artwork,now)) {
    udp.hint.pending=0;
    album.selectedAt=now;
    album.trackingOffer=false;
    ++udp.subscriptions;
    udp.nextPoll=now;
  }
  if(!due(now,udp.nextPoll)) return;
  udp.nextPoll=now+40;
  if(due(now,udp.nextSend) && canSendUdpMetadata()) {
    const size_t n=udp.subscribe(udp.bytes,name,now);
    if(n && request.currentStation() && udp.path==wg02::metadataPath()) {
      if(::send(udp.fd,udp.bytes,n,MSG_DONTWAIT)==int(n)) {
        ++udp.sent;udp.sendFailures=0;
        udp.hint.subscribed(now);
      }
      else {
        ++udp.errors;udp.nextSend=now+2000;
        if(++udp.sendFailures>=3) {udp.closePeer();return;}
      }
    }
  }
  // Never send a hint on a stale route or for a different selected station.
  // A new AWQ2 lease schedules one repeat pair if the offer hasn't matched.
  if(udp.hint.pending && udp.art && positioned && request.currentStation() &&
     request.artworkEnabled.load() && canSendUdpMetadata() &&
     udp.path==wg02::metadataPath() && wg02::roomForArtwork()) {
    const size_t n=udp.hint.field(udp.bytes,udp.token,now,
        udp.match(view.title,view.artist,true)!=nullptr);
    if(n) {
      if(::send(udp.fd,udp.bytes,n,MSG_DONTWAIT)==int(n)) ++udp.hintTx;
      else ++udp.errors;
    }
  }
  for(unsigned i=0;i<3 && request.currentStation();++i) {
    const int n=::recv(udp.fd,udp.bytes,sizeof(udp.bytes),MSG_DONTWAIT);
    if(n<0) {
      if(errno!=EAGAIN && errno!=EWOULDBLOCK && errno!=EINTR) {
        ++udp.errors;udp.closePeer();udp.waiting=true;udp.nextOpen=now+2500;
      }
      break;
    }
    if(udp.path!=wg02::metadataPath()) {udp.closePeer();break;}
    if(n>=4 && !memcmp(udp.bytes,"AWA1",4)) {
      if(udp.ready && udp.art) album.chunk(udp.bytes,size_t(n),udp.token,now);
    } else if(udp.accept(udp.bytes,size_t(n),now)) ++udp.received;
    else ++udp.rejected;
  }
}

bool serviceUdpMetadata(View& view) {
  const auto* u=udpMetadata;
  const bool valid=u && u->ready && u->path==wg02::metadataPath();
  const char* title=valid?u->title:"";
  const char* artist=valid?u->artist:"";
  const bool t=updateUdpText(view.title,reinterpret_cast<const uint8_t*>(title),strlen(title));
  const bool a=updateUdpText(view.artist,reinterpret_cast<const uint8_t*>(artist),strlen(artist));
  view.hasMetadata=valid;
  return t || a;
}
#endif

#if AWC_UDP_ARTWORK
struct SpectrumDuringArtwork {
  View& view;
  const NowPlayingRequest& request;
};

void artworkSpectrum(void* arg) {
  auto& frame = *static_cast<SpectrumDuringArtwork*>(arg);
  serviceSpectrum(frame.view, frame.request, false);
}
#endif

int16_t readSample(const uint8_t* data) {
  return int16_t(uint16_t(data[0]) | (uint16_t(data[1]) << 8));
}
}  // namespace

const lgfx::IFont& setupFont(bool heading) { return metadataFont(heading); }

DisplayResources displayResources() {
  static DisplayResources last{};
#if AWC_UDP_METADATA
  if(!sampling.test_and_set(std::memory_order_acquire)) {
    last=sampled;
    sampling.clear(std::memory_order_release);
  }
#endif
  return last;
}

// Copy a small snapshot under the display statistics guard. Never wait
// for the display task or hold the guard during formatting.
void reportArtworkProgress(PeriodicReport& out){
#if AWC_UDP_METADATA && AWC_UDP_ARTWORK
  if(!udpMetadata || sampling.test_and_set(std::memory_order_acquire))return;
  const bool changed=udpMetadata->updated;
  const auto p=udpMetadata->published;
  udpMetadata->updated=false;
  sampling.clear(std::memory_order_release);
  if(!changed)return;
  out.printf("[ART FLOW] stage=%u lease_ms=%u age_ms=%u first_ms=%u req=%u rx=%u reply_max_ms=%u hit=%u\n",
    p.stage,p.offered,p.age,p.first,p.sent,p.received,p.maxReply,p.hit);
  out.printf("[ART HOLD] aac=%u pcm=%u rssi=%u queue=%u heap=%u bt=%u other=%u warm=%u\n",
    p.audio,p.pcm,p.signal,p.queue,p.memory,p.bt,p.other,p.warm);
  if(p.jpeg || p.sdUs || p.read)
    out.printf("[ART COST] read_us=%u jpeg_us=%u lcd_us=%u sd_ms=%u calls_us=%u data_us=%u ui_ticks=%u read_max_us=%u read_jpeg_ticks=%u/%u\n",
      p.read,p.jpeg,p.lcd,p.sdSpan,p.sdUs,p.dataUs,p.sdCpu,p.readPeak,p.readTicks,p.jpegTicks);
#endif
}

// Display task only. No UI traffic may outlive its Wi-Fi session.
void suspendNowPlayingNetwork() {
#if AWC_UDP_METADATA
  networkSuspended=true;
  if(udpMetadata) udpMetadata->closePeer();
  album.cancel();
#endif
}

void prepareNowPlayingMetadata() {
#if AWC_UDP_METADATA
  networkSuspended=false;
  if(!udpMetadata) {
    void* storage=heap_caps_malloc(sizeof(UdpMetadata),psramCaps);
    if(storage) {
      udpMetadata=new(storage) UdpMetadata;
      udpMetadata->token=esp_random();
      album.flow=&udpMetadata->flow;
    } else Serial.println("[NOW UDP] PSRAM unavailable");
  }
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
                       const char* stationName, StationLogo* logo, bool visible, bool redraw) {
#if !AWC_UDP_METADATA
  if (!visible) return;
#endif
  static View* view = []() -> View* {
    void* storage = heap_caps_malloc(sizeof(View), psramCaps);
    return storage ? new (storage) View : nullptr;
  }();
  if (!view || !request.currentStation()) return;
#if AWC_UDP_METADATA
  viewBytes=sizeof(View);
#endif
  spectrumInput.store(&view->capture, std::memory_order_release);
  if (view->station != request.station || view->stationGeneration != request.stationGeneration) {
    view->station = request.station;
    view->stationGeneration = request.stationGeneration;
    view->title[0] = view->artist[0] = '\0';
    view->hasMetadata = false;
    view->positionedText = false;
    view->lastSingaporeLog = 0;
    memset(view->heights, 0, sizeof(view->heights));
    for (auto& bar : view->bars) bar.reset(0, millis());
    view->nextPoll = millis();
    view->deferredDelay = 1000;
    redraw = true;
  }
#if AWC_UDP_METADATA
  bool metadataChanged = false;
  bool useUdpText = !request.singaporeMetadata;
  if (request.singaporeMetadata) {
    SingaporeText text{};
    if (request.singaporeMetadata->snapshot(request.stationGeneration, text)) {
      if (text.legacy) {
        if (view->positionedText) {
          view->title[0] = view->artist[0] = '\0';
          view->hasMetadata = false;
          view->positionedText = false;
          metadataChanged = true;
        }
        useUdpText = true;
      } else {
        view->positionedText = true;
        const bool titleChanged = updateUdpText(view->title,
            reinterpret_cast<const uint8_t*>(text.title), strlen(text.title));
        const bool artistChanged = updateUdpText(view->artist,
            reinterpret_cast<const uint8_t*>(text.artist), strlen(text.artist));
        metadataChanged = !view->hasMetadata || titleChanged || artistChanged;
        view->hasMetadata = true;
      }
    }
  }
  // The .56 PCM clock selected this snapshot. Bind artwork to that song,
  // never the broadcaster's newest marker or another listener's snapshot.
  serviceFeed(request,stationName,*view);
  if(useUdpText) metadataChanged=serviceUdpMetadata(*view) || metadataChanged;
#endif
  if (!request.current()) return;
#if AWC_UDP_ARTWORK
  const uint8_t* selectedId=udpMetadata && udpMetadata->path==wg02::metadataPath() ?
      udpMetadata->match(view->title,view->artist,view->positionedText):nullptr;
#endif
  if (!visible) {
    view->visible = false;
#if AWC_UDP_ARTWORK
    album.hide(request.artworkEnabled.load(), request.stationGeneration, view->title, view->artist,selectedId);
#endif
#if AWC_UDP_METADATA
    reportSingaporeCues(*view, request);
#endif
    return;
  }
  if (!allocateSprite(view->frame, screenWidth, screenHeight)) return;
#if AWC_UDP_METADATA
  frameBytes=screenWidth*screenHeight*2+4;
#endif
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
  if (!redraw) reportMetadataTiming(*view);
#if AWC_UDP_METADATA
  if (!redraw && !metadataChanged) reportSingaporeCues(*view, request);
#endif
  M5Canvas* albumImage = nullptr;
#if AWC_UDP_ARTWORK
  SpectrumDuringArtwork spectrum{*view, request};
  const albumArtwork::Job artworkJob{request, redraw ? nullptr : artworkSpectrum, &spectrum,
      selectedId,udpMetadata?udpMetadata->fd:-1,udpMetadata?udpMetadata->token:0u,
      udpMetadata?udpMetadata->path:0u};
  const bool artworkChanged = !networkSuspended &&
      album.update(artworkJob,stationName,view->title,view->artist);
  albumImage = album.image();
  if (!redraw && artworkChanged && request.current()) {
    const uint32_t regionStart = micros();
    view->frame.fillRect(artworkLeft, artworkTop, artworkSide, artworkSide, displayTheme::colors().bg);
    drawArtwork(*view, logo, albumImage);
    for (int row = 0; row < artworkSide && request.current(); row += 32) {
      pushRegion(*view, request, artworkLeft, artworkTop + row, artworkSide,
                 std::min(32, artworkSide - row));
      serviceSpectrum(*view, request, false);
    }
    if (albumImage && request.current()) album.displayed(micros() - regionStart);
  }
#endif
  if (redraw) {
    render(*view, request, stationName, logo, albumImage);
  } else {
    bluetoothIcon(*view,request,false);
#if AWC_UDP_METADATA
    if (metadataChanged && request.current()) {
      repaintMetadata(*view, request);
    }
#endif
  }
#if !AWC_UDP_METADATA && !defined(AWC_WG02)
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
    pollMetadata(*view, request, streamUrl);
  }
#endif
}
