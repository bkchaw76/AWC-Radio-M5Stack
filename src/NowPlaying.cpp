#include "NowPlaying.h"

#include <ArduinoJson.h>
#include <WiFi.h>
#include <esp_heap_caps.h>
#include <lwip/sockets.h>
#include <algorithm>
#include <cerrno>
#include <cmath>
#include <new>

namespace {
constexpr int screenWidth = 320;
constexpr int screenHeight = 240;
// Original Now Playing geometry and dark-theme colors from e1233dc.
constexpr int artworkLeft = 12;
constexpr int artworkTop = 48;
constexpr int artworkSide = 116;
constexpr int metadataLeft = 140;
constexpr int metadataTop = 46;
constexpr int metadataBottom = 142;
constexpr int metadataWidth = 176;
constexpr int spectrumLeft = 12;
constexpr int spectrumTop = 172;
constexpr int spectrumWidth = 288;
constexpr int spectrumHeight = 40;
constexpr int bandCount = 8;
constexpr uint32_t spectrumInterval = 80;
constexpr uint16_t background = 0x1083;
constexpr uint16_t panelColor = 0x2128;
constexpr uint16_t blue = 0x045f;
constexpr size_t headerLimit = 2048;
constexpr size_t metadataLimit = 4096;
constexpr uint32_t internalCaps = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
constexpr uint32_t psramCaps = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;
constexpr char serverHost[] = "192.168.8.8:8088";
constexpr char serverPrefix[] = "http://192.168.8.8:8088";
const IPAddress server(192, 168, 8, 8);

struct SpectrumFrame {
  static constexpr unsigned samples = 512;
  int16_t mono[samples];
  unsigned count = 0;
  unsigned rate = 0;
  unsigned generation = 0;
  std::atomic<bool> ready{false};
};

std::atomic<SpectrumFrame*> spectrumInput{nullptr};

struct View {
  M5Canvas frame{&M5.Display};
  SpectrumFrame capture;
  uint8_t* response = nullptr;
  unsigned generation = 0;
  uint32_t nextPoll = 0;
  uint32_t lastSpectrum = 0;
  uint32_t lastPcm = 0;
  int heights[bandCount] = {};
  char title[512] = {};
  char artist[512] = {};
};

class PsramJsonAllocator : public ArduinoJson::Allocator {
 public:
  void* allocate(size_t size) override { return heap_caps_malloc(size, psramCaps); }
  void deallocate(void* ptr) override { free(ptr); }
  void* reallocate(void* ptr, size_t size) override {
    return heap_caps_realloc(ptr, size, psramCaps);
  }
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

bool canFetch(const NowPlayingRequest& request, bool opening) {
  const size_t free = heap_caps_get_free_size(internalCaps);
  const size_t largest = heap_caps_get_largest_free_block(internalCaps);
  // Allow for lwIP and radio-driver allocations outside our PSRAM storage.
  const size_t minFree = opening ? 8192 : 6144;
  const size_t minBlock = opening ? 4096 : 3072;
  return request.current() && free >= minFree && largest >= minBlock &&
         request.playbackSafe(request.station, opening);
}

struct Response {
  Response(const uint8_t* body = nullptr, size_t size = 0, const char* result = "failed")
      : body(body), size(size), result(result) {}
  const uint8_t* body;
  size_t size;
  const char* result;
};

Response fetchMetadata(const NowPlayingRequest& request, const char* route, uint8_t* buffer) {
  if (!canFetch(request, true)) return {nullptr, 0, "deferred"};
  const uint32_t started = millis();
  WiFiClient client;
  if (!client.connect(server, 8088, 150)) return {nullptr, 0, "connect-failed"};
  if (!canFetch(request, false)) return {nullptr, 0, "yielded"};
  char message[640];
  const int length = snprintf(message, sizeof(message),
      "GET %s HTTP/1.0\r\nHost: %s\r\nAccept: application/json\r\nConnection: close\r\n\r\n",
      route, serverHost);
  // Use the socket directly so WiFiClient does not allocate its receive buffer.
  if (length <= 0 || size_t(length) >= sizeof(message) ||
      ::send(client.fd(), message, length, MSG_DONTWAIT) != length) return {};

  size_t received = 0, headerSize = 0, contentSize = 0;
  while (millis() - started < 500u) {
    if (!canFetch(request, false)) return {nullptr, 0, "yielded"};
    const size_t left = headerSize ? headerSize + contentSize - received
                                   : headerLimit - received;
    if (!left) return {nullptr, 0, "invalid-response"};
    const int count = ::recv(client.fd(), buffer + received, std::min(left, size_t(512)),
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

struct Glyph {
  char utf8[5];
  const lgfx::IFont* font;
  int width;
};

Glyph nextGlyph(M5Canvas& canvas, const char*& text) {
  const auto first = uint8_t(*text);
  const unsigned bytes = first < 0x80 ? 1 : first < 0xe0 ? 2 : first < 0xf0 ? 3 : 4;
  uint32_t code = first & (0xffu >> (bytes == 1 ? 0 : bytes + 1));
  unsigned length = 1;
  while (length < bytes && (uint8_t(text[length]) & 0xc0) == 0x80) {
    code = (code << 6) | (uint8_t(text[length++]) & 0x3f);
  }
  Glyph glyph{{}, &fonts::efontTW_16, 0};
  lgfx::FontMetrics metrics{};
  if (length != bytes || code < 0x20 || code > 0xffff) {
    glyph.utf8[0] = code < 0x20 ? ' ' : '?';
  } else {
    memcpy(glyph.utf8, text, length);
    if (!glyph.font->updateFontMetric(&metrics, code)) glyph.font = &fonts::efontCN_16;
  }
  text += length;
  glyph.width = canvas.textWidth(glyph.utf8, glyph.font);
  return glyph;
}

const char* drawLine(M5Canvas& canvas, const char* text, int x, int y, float scale,
                     uint16_t color, bool wrap = false) {
  canvas.setTextDatum(top_left);
  canvas.setTextSize(scale);
  canvas.setTextColor(color);
  Glyph glyphs[80];
  size_t count = 0;
  int width = 0;
  while (*text && count < sizeof(glyphs) / sizeof(glyphs[0])) {
    const char* next = text;
    const Glyph glyph = nextGlyph(canvas, next);
    if (width + glyph.width > metadataWidth) break;
    text = next;
    glyphs[count++] = glyph;
    width += glyph.width;
  }
  const bool truncated = *text && !wrap;
  const int dotsWidth = truncated ? canvas.textWidth("...", &fonts::efontTW_16) : 0;
  while (count && width + dotsWidth > metadataWidth) width -= glyphs[--count].width;
  for (size_t i = 0; i < count; ++i) {
    canvas.drawString(glyphs[i].utf8, x, y, glyphs[i].font);
    x += glyphs[i].width;
  }
  if (truncated) canvas.drawString("...", x, y, &fonts::efontTW_16);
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
  view.frame.fillRect(metadataLeft, metadataTop, screenWidth - metadataLeft,
                      metadataBottom - metadataTop, background);
  drawLine(view.frame, "LIVE RADIO", metadataLeft, 48, 0.75f, blue);
  const char* rest = drawLine(view.frame, stationName, metadataLeft, 65, 1.125f, TFT_WHITE, true);
  if (*rest) drawLine(view.frame, rest, metadataLeft, 83, 1.125f, TFT_WHITE);
  drawLine(view.frame, view.title, metadataLeft, 102, 1.0f, TFT_WHITE);
  drawLine(view.frame, view.artist, metadataLeft, 126, 0.875f, TFT_WHITE);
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
  drawLine(view.frame, "GTA VI Radio", 12, 10, 1.125f, TFT_WHITE);
  view.frame.fillRoundRect(artworkLeft, artworkTop, artworkSide, artworkSide, 8, panelColor);
  if (logo) {
    const float scale = float(artworkSide) / logo->width();
    view.frame.setClipRect(artworkLeft, artworkTop, artworkSide, artworkSide);
    logo->pushRotateZoom(&view.frame, artworkLeft + artworkSide / 2,
                         artworkTop + artworkSide / 2, 0, scale, scale);
    view.frame.clearClipRect();
  } else {
    view.frame.drawCircle(70, 101, 34, 0x6473);
    view.frame.drawCircle(70, 101, 13, blue);
    view.frame.fillCircle(70, 101, 3, TFT_WHITE);
    drawLine(view.frame, "GTA VI RADIO", 28, 149, 0.75f, TFT_WHITE);
  }
  drawMetadata(view, stationName);
  drawSpectrum(view);
  pushRegion(view, request, 0, 0, screenWidth, screenHeight);
}

void serviceSpectrum(View& view, const NowPlayingRequest& request) {
  const uint32_t now = millis();
  if (!request.current() || now - view.lastSpectrum < spectrumInterval) return;
  view.lastSpectrum = now;
  int heights[bandCount] = {};
  auto& capture = view.capture;
  if (capture.ready.load(std::memory_order_acquire)) {
    if (capture.generation == request.generation) {
      static constexpr float frequencies[bandCount] = {80, 160, 320, 640, 1250, 2500, 5000, 10000};
      view.lastPcm = now;
      for (int band = 0; band < bandCount; ++band) {
        const float coefficient = 2 * cosf(6.2831853f * frequencies[band] / capture.rate);
        float q1 = 0, q2 = 0;
        for (int16_t sample : capture.mono) {
          const float q = sample + coefficient * q1 - q2;
          q2 = q1;
          q1 = q;
        }
        const float power = sqrtf(std::max(0.0f, q1*q1 + q2*q2 - coefficient*q1*q2)) / capture.count;
        const int level = int(std::min(24.0f, 8 * log10f(1 + power / 20)));
        heights[band] = level * spectrumHeight / 24;
      }
    }
    capture.count = 0;
    capture.ready.store(false, std::memory_order_release);
  } else if (now - view.lastPcm < 3 * spectrumInterval) {
    return;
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
  char route[512];
  if (!stream || snprintf(route, sizeof(route), "%.*s/now", int(stream - originalPath), originalPath)
                     >= int(sizeof(route))) return;
  const Response response = fetchMetadata(request, route, view.response);
  if (!response.body) {
    if (request.current()) logFetch("metadata", response.result, 0, started);
    return;
  }
  if (!request.current()) return;

  PsramJsonAllocator allocator;
  JsonDocument filter(&allocator), metadata(&allocator);
  filter["title"] = true;
  filter["artist"] = true;
  const auto error = deserializeJson(metadata, response.body, response.size,
                                     DeserializationOption::Filter(filter));
  if (error || !metadata["title"].is<const char*>()) {
    logFetch("metadata", error ? error.c_str() : "missing-title", response.size, started);
    return;
  }
  const bool titleChanged = setText(view.title, metadata["title"] | "");
  const bool artistChanged = setText(view.artist, metadata["artist"] | "");
  if (titleChanged || artistChanged) {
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
    memset(view->heights, 0, sizeof(view->heights));
    view->nextPoll = millis();
    redraw = true;
  }
  if (redraw) render(*view, request, stationName, logo);
  serviceSpectrum(*view, request);
  if (!request.current() || strncmp(streamUrl, serverPrefix, sizeof(serverPrefix) - 1) ||
      streamUrl[sizeof(serverPrefix) - 1] != '/') return;
  if (!view->response) {
    view->response = static_cast<uint8_t*>(heap_caps_malloc(headerLimit + metadataLimit + 1, psramCaps));
    if (!view->response) return;
  }
  if (due(millis(), view->nextPoll)) {
    pollMetadata(*view, request, streamUrl, stationName);
  }
}
