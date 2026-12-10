#include "NowPlaying.h"
#include "StationLogo.h"

#include <ArduinoJson.h>
#include <SD.h>
#include <WiFi.h>
#include <esp_heap_caps.h>
#include <lgfx/utility/lgfx_tjpgd.h>
#include <lwip/sockets.h>
#include <algorithm>
#include <cerrno>
#include <new>

namespace {
constexpr int screenWidth = 320;
constexpr int screenHeight = 240;
constexpr int artworkSide = 176;
constexpr int artworkTop = 8;
constexpr int artworkLeft = (screenWidth - artworkSide) / 2;
constexpr int textTop = 188;
constexpr int thumbnailSide = 160;
constexpr size_t headerLimit = 2048;
constexpr size_t metadataLimit = 4096;
constexpr size_t artworkLimit = 24 * 1024;
constexpr size_t jpegPoolBytes = 3900;  // M5GFX TJpgDec workspace size.
constexpr uint32_t internalCaps = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
constexpr uint32_t psramCaps = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;
constexpr char serverHost[] = "192.168.8.8:8088";
constexpr char serverPrefix[] = "http://192.168.8.8:8088";
constexpr char artworkPrefix[] = "/api/artwork/";
constexpr char cacheDir[] = "/album-art";
constexpr char exportDir[] = "/artwork";
constexpr char temporary[] = "/album-art/pending.tmp";
const IPAddress server(192, 168, 8, 8);

struct View {
  M5Canvas frame{&M5.Display};
  M5Canvas thumbnail{&M5.Display};
  uint8_t* response = nullptr;
  uint8_t* jpegPool = nullptr;
  unsigned generation = 0;
  uint32_t nextPoll = 0;
  uint32_t nextArtwork = 0;
  char title[512] = {};
  char artist[512] = {};
  char artworkKey[65] = {};
  bool hasThumbnail = false;
  bool cacheChecked = false;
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
  Serial.printf("[ART] %s %s bytes=%u ms=%u internal=%u largest=%u min=%u psram=%u stack_free=%u\n",
                operation, result, unsigned(bytes), unsigned(millis() - started),
                unsigned(heap_caps_get_free_size(internalCaps)),
                unsigned(heap_caps_get_largest_free_block(internalCaps)),
                unsigned(heap_caps_get_minimum_free_size(internalCaps)),
                unsigned(heap_caps_get_free_size(psramCaps)),
                unsigned(uxTaskGetStackHighWaterMark(nullptr)));
}

bool canFetch(const NowPlayingRequest& request, bool artwork, bool opening) {
  const size_t free = heap_caps_get_free_size(internalCaps);
  const size_t largest = heap_caps_get_largest_free_block(internalCaps);
  // Allow for lwIP and radio-driver allocations outside our PSRAM storage.
  const size_t minFree = artwork ? (opening ? 16384 : 12288) : (opening ? 8192 : 6144);
  const size_t minBlock = artwork ? (opening ? 8192 : 6144) : (opening ? 4096 : 3072);
  return request.current() && free >= minFree && largest >= minBlock &&
         request.playbackSafe(request.station, artwork, opening);
}

struct Response {
  Response(const uint8_t* body = nullptr, size_t size = 0, const char* result = "failed")
      : body(body), size(size), result(result) {}
  const uint8_t* body;
  size_t size;
  const char* result;
};

Response fetch(const NowPlayingRequest& request, const char* route, uint8_t* buffer,
               bool artwork) {
  if (!canFetch(request, artwork, true)) return {nullptr, 0, "deferred"};
  const uint32_t started = millis();
  const size_t bodyLimit = artwork ? artworkLimit : metadataLimit;
  WiFiClient client;
  if (!client.connect(server, 8088, 150)) return {nullptr, 0, "connect-failed"};
  if (!canFetch(request, artwork, false)) return {nullptr, 0, "yielded"};
  char message[640];
  const int length = snprintf(message, sizeof(message),
      "GET %s HTTP/1.0\r\nHost: %s\r\nAccept: %s\r\nConnection: close\r\n\r\n",
      route, serverHost, artwork ? "image/jpeg" : "application/json");
  // Use the socket directly so WiFiClient does not allocate its receive buffer.
  if (length <= 0 || size_t(length) >= sizeof(message) ||
      ::send(client.fd(), message, length, MSG_DONTWAIT) != length) return {};

  size_t received = 0, headerSize = 0, contentSize = 0;
  while (millis() - started < (artwork ? 1250u : 500u)) {
    if (!canFetch(request, artwork, false)) return {nullptr, 0, "yielded"};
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
          if (contentSize || !size || size > bodyLimit || (*after && *after != '\r')) return {};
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

struct JpegInput {
  const uint8_t* data;
  size_t remaining;
  M5Canvas& sprite;
  int x = 0;
  int y = 0;

  JpegInput(const uint8_t* data, size_t size, M5Canvas& sprite)
      : data(data), remaining(size), sprite(sprite) {}
};

uint32_t readJpeg(void* context, uint8_t* dest, uint32_t size) {
  auto& input = *static_cast<JpegInput*>(context);
  size = std::min(size_t(size), input.remaining);
  if (dest) memcpy(dest, input.data, size);
  input.data += size;
  input.remaining -= size;
  return size;
}

uint32_t drawJpegBlock(void* context, void* bitmap, JRECT* bounds) {
  auto& input = *static_cast<JpegInput*>(context);
  input.sprite.pushImage(input.x + bounds->left, input.y + bounds->top, bounds->right - bounds->left + 1,
                         bounds->bottom - bounds->top + 1, static_cast<lgfx::bgr888_t*>(bitmap));
  return 1;
}

bool decodeThumbnail(View& view, const uint8_t* data, size_t size, bool fromExport = false) {
  if (size < 4 || data[0] != 0xff || data[1] != 0xd8 ||
      data[size - 2] != 0xff || data[size - 1] != 0xd9) return false;
  if (!view.jpegPool) view.jpegPool = static_cast<uint8_t*>(heap_caps_malloc(jpegPoolBytes, psramCaps));
  if (!view.jpegPool || !allocateSprite(view.thumbnail, thumbnailSide, thumbnailSide)) return false;
  JpegInput input{data, size, view.thumbnail};
  lgfxJdec decoder{};
  if (lgfx_jd_prepare(&decoder, readJpeg, view.jpegPool, jpegPoolBytes, &input) != JDR_OK ||
      !decoder.width || !decoder.height || decoder.width > thumbnailSide ||
      decoder.height > thumbnailSide) return false;
  if (decoder.width != thumbnailSide || decoder.height != thumbnailSide) {
    // The server ZIP preserves the image's aspect ratio within a 160px box.
    if (!fromExport) return false;
    view.thumbnail.fillScreen(TFT_BLACK);
    input.x = (thumbnailSide - decoder.width) / 2;
    input.y = (thumbnailSide - decoder.height) / 2;
  }
  return lgfx_jd_decomp(&decoder, drawJpegBlock, 0) == JDR_OK;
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

void drawLine(M5Canvas& canvas, const char* text, int y, float scale, uint16_t color) {
  constexpr int maxWidth = screenWidth - 20;
  canvas.setTextDatum(middle_left);
  canvas.setTextSize(scale);
  canvas.setTextColor(color);
  Glyph glyphs[80];
  size_t count = 0;
  int width = 0;
  while (*text && count < sizeof(glyphs) / sizeof(glyphs[0])) {
    const Glyph glyph = nextGlyph(canvas, text);
    if (width + glyph.width > maxWidth) {
      text = "...";
      break;
    }
    glyphs[count++] = glyph;
    width += glyph.width;
  }
  const bool truncated = *text != '\0';
  const int dotsWidth = truncated ? canvas.textWidth("...", &fonts::efontTW_16) : 0;
  while (count && width + dotsWidth > maxWidth) width -= glyphs[--count].width;
  int x = (screenWidth - width - dotsWidth) / 2;
  for (size_t i = 0; i < count; ++i) {
    canvas.drawString(glyphs[i].utf8, x, y, glyphs[i].font);
    x += glyphs[i].width;
  }
  if (truncated) canvas.drawString("...", x, y, &fonts::efontTW_16);
}

void render(View& view, const NowPlayingRequest& request, const char* stationName,
            M5Canvas* logo, bool full, bool image, bool text) {
  if (!request.current() || (!full && !image && !text)) return;
  if (full) view.frame.fillScreen(TFT_BLACK);
  if (full || image) {
    view.frame.fillRect(artworkLeft, artworkTop, artworkSide, artworkSide, TFT_BLACK);
    M5Canvas* source = view.hasThumbnail ? &view.thumbnail : logo;
    if (source) {
      const float scale = float(artworkSide) / source->width();
      source->pushRotateZoom(&view.frame, screenWidth / 2, artworkTop + artworkSide / 2,
                            0, scale, scale);
    }
  }
  if (full || text) {
    view.frame.fillRect(0, textTop, screenWidth, screenHeight - textTop, TFT_BLACK);
    drawLine(view.frame, *view.title ? view.title : stationName, 201, 1.0f, TFT_WHITE);
    drawLine(view.frame, view.artist, 225, 0.75f, TFT_LIGHTGREY);
  }
  if (!request.current()) return;
  auto& display = M5.Display;
  const int top = full ? 0 : image ? artworkTop : textTop;
  const int bottom = full || text ? screenHeight : artworkTop + artworkSide;
  const int x = !full && image && !text ? artworkLeft : 0;
  const int width = !full && image && !text ? artworkSide : screenWidth;
  // Bound each LCD transaction and yield to the audio network task on core 0.
  for (int y = top; y < bottom && request.current(); y += 32) {
    display.setClipRect(x, y, width, std::min(32, bottom - y));
    view.frame.pushSprite(0, 0);
    display.waitDMA();
    delay(1);
  }
  display.clearClipRect();
}

bool setText(char (&text)[512], const char* value) {
  if (!strncmp(text, value, sizeof(text) - 1)) return false;
  strlcpy(text, value, sizeof(text));
  return true;
}

const char* artworkKey(const char* route) {
  constexpr size_t prefixLength = sizeof(artworkPrefix) - 1;
  if (strncmp(route, artworkPrefix, prefixLength)) return "";
  const char* key = route + prefixLength;
  // ESP32 places newlib's strspn in constrained IRAM. Only validate this hex key.
  for (size_t i = 0; i < 64; ++i) {
    const char c = key[i];
    if ((c < '0' || c > '9') && (c < 'a' || c > 'f')) return "";
  }
  return key[64] == '\0' ? key : "";
}

void checkCache(View& view, const NowPlayingRequest& request) {
  if (view.cacheChecked || !*view.artworkKey || !request.current() ||
      heap_caps_get_free_size(internalCaps) < 4096) return;
  view.cacheChecked = true;
  if (!displayCacheReady()) return;
  const uint32_t started = millis();
  char path[sizeof(cacheDir) + 70];
  snprintf(path, sizeof(path), "%s/%s.jpg", cacheDir, view.artworkKey);
  const size_t cached = readDisplayCache(path, view.response, artworkLimit);
  view.hasThumbnail = cached && decodeThumbnail(view, view.response, cached);
  if (view.hasThumbnail) {
    logFetch("cache", "hit", cached, started);
    return;
  }
  if (!request.current() || heap_caps_get_free_size(internalCaps) < 4096) {
    view.cacheChecked = false;
    return;
  }
  snprintf(path, sizeof(path), "%s/%s.jpg", exportDir, view.artworkKey);
  const size_t exported = readDisplayCache(path, view.response, artworkLimit);
  view.hasThumbnail = exported && decodeThumbnail(view, view.response, exported, true);
  logFetch("cache", view.hasThumbnail ? "sd-export-hit" : (cached || exported) ? "invalid" : "miss",
           exported ? exported : cached, started);
}

void pollMetadata(View& view, const NowPlayingRequest& request, const char* streamUrl,
                  const char* stationName, M5Canvas* logo) {
  const uint32_t started = millis();
  view.nextPoll = started + 6000;
  const char* originalPath = streamUrl + sizeof(serverPrefix) - 1;
  const char* stream = strstr(originalPath, "/stream?");
  char route[512];
  if (!stream || snprintf(route, sizeof(route), "%.*s/now", int(stream - originalPath), originalPath)
                     >= int(sizeof(route))) return;
  const Response response = fetch(request, route, view.response, false);
  if (!response.body) {
    if (request.current()) logFetch("metadata", response.result, 0, started);
    return;
  }
  if (!request.current()) return;

  PsramJsonAllocator allocator;
  JsonDocument filter(&allocator), metadata(&allocator);
  filter["title"] = true;
  filter["artist"] = true;
  filter["artwork"] = true;
  const auto error = deserializeJson(metadata, response.body, response.size,
                                     DeserializationOption::Filter(filter));
  if (error || !metadata["title"].is<const char*>()) {
    logFetch("metadata", error ? error.c_str() : "missing-title", response.size, started);
    return;
  }
  const bool titleChanged = setText(view.title, metadata["title"] | "");
  const bool artistChanged = setText(view.artist, metadata["artist"] | "");
  const char* key = artworkKey(metadata["artwork"] | "");
  const bool imageChanged = strcmp(key, view.artworkKey) != 0;
  const bool hadThumbnail = view.hasThumbnail;
  if (imageChanged) {
    strlcpy(view.artworkKey, key, sizeof(view.artworkKey));
    view.hasThumbnail = false;
    view.cacheChecked = false;
    view.nextArtwork = millis();
    checkCache(view, request);
  }
  if (titleChanged || artistChanged || imageChanged) {
    logFetch("metadata", "updated", response.size, started);
    render(view, request, stationName, logo, false, imageChanged && (hadThumbnail || view.hasThumbnail),
           titleChanged || artistChanged);
  }
}

void fetchArtwork(View& view, const NowPlayingRequest& request, const char* stationName,
                  M5Canvas* logo) {
  checkCache(view, request);
  if (view.hasThumbnail) {
    render(view, request, stationName, logo, false, true, false);
    return;
  }
  const uint32_t started = millis();
  char route[sizeof(artworkPrefix) + 74];
  snprintf(route, sizeof(route), "%s%s?size=160", artworkPrefix, view.artworkKey);
  const Response response = fetch(request, route, view.response, true);
  if (!request.current()) return;
  view.nextArtwork = millis() + (response.body ? 30000 : 12000);
  if (!response.body || !decodeThumbnail(view, response.body, response.size)) {
    logFetch("download", response.body ? "invalid-jpeg" : response.result, response.size, started);
    return;
  }
  if (!request.current()) return;
  view.hasThumbnail = true;
  bool saved = false;
  if (heap_caps_get_free_size(internalCaps) >= 8192 && displayCacheReady() &&
      (SD.exists(cacheDir) || SD.mkdir(cacheDir))) {
    char path[sizeof(cacheDir) + 70];
    snprintf(path, sizeof(path), "%s/%s.jpg", cacheDir, view.artworkKey);
    saved = saveDisplayCache(path, temporary, response.body, response.size);
  }
  logFetch("download", saved ? "saved" : "display-only", response.size, started);
  render(view, request, stationName, logo, false, true, false);
}
}  // namespace

void serviceNowPlaying(const NowPlayingRequest& request, const char* streamUrl,
                       const char* stationName, M5Canvas* logo, bool redraw) {
  static View* view = []() -> View* {
    void* storage = heap_caps_malloc(sizeof(View), psramCaps);
    return storage ? new (storage) View : nullptr;
  }();
  if (!view || !allocateSprite(view->frame, screenWidth, screenHeight)) return;
  if (view->generation != request.generation) {
    view->generation = request.generation;
    view->title[0] = view->artist[0] = view->artworkKey[0] = '\0';
    view->hasThumbnail = false;
    view->nextPoll = millis();
    redraw = true;
  }
  render(*view, request, stationName, logo, redraw, false, false);
  if (!request.current() || strncmp(streamUrl, serverPrefix, sizeof(serverPrefix) - 1) ||
      streamUrl[sizeof(serverPrefix) - 1] != '/') return;
  if (!view->response) {
    view->response = static_cast<uint8_t*>(heap_caps_malloc(headerLimit + artworkLimit + 1, psramCaps));
    if (!view->response) return;
  }
  if (due(millis(), view->nextPoll)) {
    pollMetadata(*view, request, streamUrl, stationName, logo);
  } else if (*view->artworkKey && !view->hasThumbnail && due(millis(), view->nextArtwork)) {
    fetchArtwork(*view, request, stationName, logo);
  }
}
