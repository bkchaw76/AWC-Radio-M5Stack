#include "StationLogo.h"

#include <Arduino.h>
#include <ArduinoJson.h>
#include <M5Unified.h>
#include <SD.h>
#include <SPI.h>
#include <WiFi.h>
#include <esp_heap_caps.h>
#include <lwip/sockets.h>
#include <mbedtls/sha256.h>
#include <algorithm>

namespace {
constexpr size_t imageLimit = 128 * 1024;
constexpr size_t metadataLimit = 4096;
constexpr unsigned maxCacheEntries = 64; // At most 8 MiB of newly cached images.
constexpr unsigned side = 240;
constexpr char artworkQuery[] = "?size=240";
constexpr uint32_t internalCaps = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
constexpr uint32_t psramCaps = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;
constexpr char cacheDir[] = "/station-logos"; // Reuse existing logo hashes.
constexpr char tempPath[] = "/station-logos/pending.tmp";
constexpr char streamPrefix[] = "http://192.168.8.8:8088/api/stations/";
const IPAddress server(192, 168, 8, 8);
constexpr uint16_t serverPort = 8088;

bool mountCache() {
  constexpr int sdCs = 4;
  digitalWrite(sdCs, HIGH);
  pinMode(sdCs, OUTPUT);
  SPI.begin(18, 38, 23, sdCs);
  if (!SD.begin(sdCs, SPI, 8000000)) return false;
  if (!SD.exists(cacheDir) && !SD.mkdir(cacheDir)) return false;
  SD.remove(tempPath);
  return true;
}

bool hasHeadroom() {
  return heap_caps_get_free_size(internalCaps) >= 8192 &&
         heap_caps_get_largest_free_block(internalCaps) >= 3072;
}

bool canContinue(const ArtworkControl& control, uint32_t revision) {
  return control.streamReady.load() && control.revision.load() == revision;
}

void diagnostics(const char* operation, size_t bytes, uint32_t started) {
  Serial.printf("[ART] %s bytes=%u ms=%u internal_free=%u internal_min=%u "
                "internal_largest=%u psram_free=%u stack_free=%u\n",
                operation, unsigned(bytes), unsigned(millis() - started),
                unsigned(heap_caps_get_free_size(internalCaps)),
                unsigned(heap_caps_get_minimum_free_size(internalCaps)),
                unsigned(heap_caps_get_largest_free_block(internalCaps)),
                unsigned(heap_caps_get_free_size(psramCaps)),
                unsigned(uxTaskGetStackHighWaterMark(nullptr)));
}

size_t readCache(const char* path, uint8_t* data) {
  File file = SD.open(path, FILE_READ);
  if (!file) return 0;
  const size_t size = file.size();
  return size && size <= imageLimit && file.read(data, size) == size ? size : 0;
}

bool hexId(const char* text) {
  for (unsigned i = 0; i < 64; ++i) {
    const unsigned char c = text[i];
    if (!(c >= '0' && c <= '9') && !((c | 0x20) >= 'a' && (c | 0x20) <= 'f'))
      return false;
  }
  return true;
}

bool makeCacheRoom() {
  // Evict on write only. Old installation entries are included in the bound.
  for (;;) {
    File dir = SD.open(cacheDir);
    if (!dir) return false;
    unsigned count = 0;
    char victim[sizeof(cacheDir) + 70] = {};
    time_t oldest = 0;
    for (File entry = dir.openNextFile(); entry; entry = dir.openNextFile()) {
      const char* name = entry.name();
      const size_t length = strlen(name);
      if (entry.isDirectory() || length != 68 ||
          (strcmp(name + 64, ".png") && strcmp(name + 64, ".jpg")) ||
          !hexId(name)) continue;
      ++count;
      const time_t modified = entry.getLastWrite();
      if (!victim[0] || modified < oldest) {
        snprintf(victim, sizeof(victim), "%s/%s", cacheDir, name);
        oldest = modified;
      }
    }
    dir.close();
    if (count < maxCacheEntries) return true;
    if (!victim[0] || !SD.remove(victim)) return false;
  }
}

bool saveCache(const char* path, const uint8_t* data, size_t size) {
  if (!makeCacheRoom()) return false;
  if (SD.exists(tempPath) && !SD.remove(tempPath)) return false;
  File file = SD.open(tempPath, FILE_WRITE);
  if (!file) return false;
  const size_t written = file.write(data, size);
  file.flush();
  file.close();
  if (written == size && SD.rename(tempPath, path)) return true;
  SD.remove(tempPath);
  return false;
}

size_t download(const char* path, uint8_t* data, size_t limit,
                    const ArtworkControl& control, uint32_t revision, bool requireThumbnail) {
  if (WiFi.status() != WL_CONNECTED) return 0;
  WiFiClient client;
  const uint32_t started = millis();
  if (!client.connect(server, serverPort, 750) || !canContinue(control, revision)) return 0;
  char request[640];
  const int length = snprintf(request, sizeof(request),
      "GET %s HTTP/1.0\r\nHost: 192.168.8.8:8088\r\nAccept: */*\r\n"
      "Connection: close\r\n\r\n", path);
  if (length <= 0 || size_t(length) >= sizeof(request) ||
      ::send(client.fd(), request, length, MSG_DONTWAIT) != length) return 0;

  // Accept the original server's length-delimited response. Bound headers,
  // payload, and total elapsed time, including slow or interrupted responses.
  char line[512];
  size_t lineUsed = 0, headers = 0, expected = 0, received = 0;
  bool body = false, thumbnail = false;
  while (millis() - started < 3000 && canContinue(control, revision)) {
    int available = client.available();
    if (available <= 0) {
      if (!client.connected()) break;
      delay(1);
      continue;
    }
    if (body) {
      const size_t chunk = std::min({size_t(available), expected - received, size_t(2048)});
      const int count = client.read(data + received, chunk);
      if (count <= 0) return 0;
      received += count;
      if (received == expected) return received;
      delay(1);
      continue;
    }
    const int byte = client.read();
    if (byte < 0 || ++headers > 2048 || lineUsed >= sizeof(line) - 1) return 0;
    if (byte != '\n') {
      line[lineUsed++] = char(byte);
      continue;
    }
    if (!lineUsed || line[lineUsed - 1] != '\r') return 0;
    line[--lineUsed] = '\0';
    if (headers == lineUsed + 2) {
      if (strncmp(line, "HTTP/1.", 7) || lineUsed < 12 || strncmp(line + 8, " 200", 4) ||
          (lineUsed > 12 && line[12] != ' ')) return 0;
    } else if (!lineUsed) {
      if (!expected || (requireThumbnail && !thumbnail)) return 0;
      body = true;
    } else if (!strncasecmp(line, "X-AWC-Artwork-Size: 240", sizeof("X-AWC-Artwork-Size: 240"))) {
      thumbnail = true;
    } else if (!strncasecmp(line, "Content-Length:", 15)) {
      char* end = nullptr;
      const unsigned long size = strtoul(line + 15, &end, 10);
      if (expected || !size || size > limit || *end) return 0;
      expected = size;
    } else if (!strncasecmp(line, "Transfer-Encoding:", 18)) {
      return 0;
    }
    lineUsed = 0;
  }
  return 0;
}


size_t fetch(const char* path, uint8_t* data, size_t limit,
             ArtworkControl& control, uint32_t revision, bool requireThumbnail = false) {
  if (!canContinue(control, revision) || !hasHeadroom()) return 0;
  uint32_t idle = 0;
  if (!control.httpBusy.compare_exchange_strong(idle, 1)) return 0;
  const uint32_t started = millis();
  const size_t count = canContinue(control, revision)
      ? download(path, data, limit, control, revision, requireThumbnail) : 0;
  control.httpBusy.store(0);
  diagnostics(limit == metadataLimit ? "metadata" : "image HTTP", count, started);
  return count;
}

struct PsramJsonAllocator : ArduinoJson::Allocator {
  void* allocate(size_t size) override { return heap_caps_malloc(size, psramCaps); }
  void deallocate(void* pointer) override { heap_caps_free(pointer); }
  void* reallocate(void* pointer, size_t size) override {
    return heap_caps_realloc(pointer, size, psramCaps);
  }
};

constexpr char artworkPrefix[] = "/api/artwork/";
constexpr size_t originalArtRouteSize = sizeof(artworkPrefix) + 64;
constexpr size_t artRouteSize = originalArtRouteSize + sizeof(artworkQuery) - 1;

void readArtworkRoute(const uint8_t* data, size_t size, char (&route)[artRouteSize]) {
  route[0] = '\0';
  if (!size) return;
  PsramJsonAllocator allocator;
  JsonDocument metadata(&allocator);
  if (deserializeJson(metadata, data, size, DeserializationOption::NestingLimit(5))) return;

  // The original GUI treats absent or empty kind as song for older servers.
  if (!metadata["kind"].isNull() && !metadata["kind"].is<const char*>()) return;
  const char* kind = metadata["kind"] | "";
  if (*kind && (strlen(kind) != 4 || (kind[0] | 0x20) != 's' ||
                (kind[1] | 0x20) != 'o' || (kind[2] | 0x20) != 'n' ||
                (kind[3] | 0x20) != 'g')) return;
  const char* path = metadata["artwork"] | "";
  constexpr size_t prefixLength = sizeof(artworkPrefix) - 1;
  if (strncmp(path, artworkPrefix, prefixLength)) return;
  const char* id = path + prefixLength;
  if (strlen(id) != 64 || !hexId(id)) return;
  snprintf(route, sizeof(route), "%s%s", path, artworkQuery);
}

uint32_t pngWord(const uint8_t* p) {
  return (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) | (uint32_t(p[2]) << 8) | p[3];
}

bool imageSize(const uint8_t* data, size_t size, bool album, unsigned& width, unsigned& height) {
  static constexpr uint8_t pngHeader[] = {137,80,78,71,13,10,26,10,0,0,0,13,'I','H','D','R'};
  if (!album) {
    if (size < 33 || memcmp(data, pngHeader, sizeof(pngHeader))) return false;
    width = pngWord(data + 16);
    height = pngWord(data + 20);
    return true;
  }

  if (size < 4 || data[0] != 0xff || data[1] != 0xd8 ||
      data[size - 2] != 0xff || data[size - 1] != 0xd9) return false;
  size_t offset = 2;
  while (offset + 4 <= size && data[offset++] == 0xff) {
    while (offset < size && data[offset] == 0xff) ++offset;
    if (offset + 3 > size) return false;
    const uint8_t marker = data[offset++];
    const size_t length = (unsigned(data[offset]) << 8) | data[offset + 1];
    if (length < 2 || length > size - offset || marker == 0xda) return false;
    if ((marker == 0xc0 || marker == 0xc2) && length >= 8) {
      height = (unsigned(data[offset + 3]) << 8) | data[offset + 4];
      width = (unsigned(data[offset + 5]) << 8) | data[offset + 6];
      return true;
    }
    offset += length;
  }
  return false;
}

uint32_t decode(M5Canvas& canvas, const uint8_t* data, size_t size, bool album,
                unsigned maxDimension) {
  unsigned width = 0, height = 0;
  if (!imageSize(data, size, album, width, height) || !width || !height ||
      width > maxDimension || height > maxDimension) return 0;
  const float scale = float(side) / std::max(width, height);
  const unsigned fittedWidth = std::max(1u, unsigned(width * scale + 0.5f));
  const unsigned fittedHeight = std::max(1u, unsigned(height * scale + 0.5f));
  canvas.fillScreen(TFT_BLACK);
  const bool decoded = album
      ? canvas.drawJpg(data, size, 0, 0, side, side, 0, 0, scale, scale, middle_center)
      : canvas.drawPng(data, size, 0, 0, side, side, 0, 0, scale, scale, middle_center);
  canvas.releasePngMemory();
  return decoded ? (fittedWidth << 16) | fittedHeight : 0;
}

enum class ImageResult { shown, unavailable, deferred };

constexpr size_t cachePathSize = sizeof(cacheDir) + 69;

bool imageCachePath(const char* route, bool album, char (&path)[cachePathSize]) {
  unsigned char digest[32];
  if (mbedtls_sha256_ret(reinterpret_cast<const unsigned char*>(route),
                         strlen(route), digest, 0)) return false;
  const int prefix = snprintf(path, sizeof(path), "%s/", cacheDir);
  for (size_t i = 0; i < sizeof(digest); ++i)
    snprintf(path + prefix + 2 * i, 3, "%02x", unsigned(digest[i]));
  strcpy(path + prefix + 64, album ? ".jpg" : ".png");
  return true;
}

ImageResult showImage(const char* route, bool album, bool cacheReady, M5Canvas& canvas,
                      uint8_t* data, ArtworkControl& control, uint32_t revision,
                      uint32_t& lastDownload, bool cacheOnly = false) {
  if (!hasHeadroom() || control.revision.load() != revision) return ImageResult::deferred;
  char path[cachePathSize];
  if (!imageCachePath(route, album, path)) return ImageResult::unavailable;

  const uint32_t started = millis();
  const unsigned maxDimension = album ? side : 512;
  size_t size = cacheReady ? readCache(path, data) : 0;
  uint32_t bounds = size ? decode(canvas, data, size, album, maxDimension) : 0;
  bool hit = bounds != 0;
  if (!hit) {
    if (cacheOnly || !canContinue(control, revision) ||
        millis() - lastDownload < 3000 || !hasHeadroom()) return ImageResult::deferred;
    lastDownload = millis();
    size = fetch(route, data, imageLimit, control, revision, album);
    if (!canContinue(control, revision)) return ImageResult::deferred;
    if (size && !hasHeadroom()) return ImageResult::deferred;
    bounds = size ? decode(canvas, data, size, album, maxDimension) : 0;
    if (!bounds && album) {
      // Older servers may ignore the query and return the original. Download
      // through its own URL and retain the existing byte and decoder limits.
      char original[originalArtRouteSize];
      memcpy(original, route, sizeof(original) - 1);
      original[sizeof(original) - 1] = '\0';
      if (!imageCachePath(original, true, path)) return ImageResult::unavailable;
      if (!canContinue(control, revision) || !hasHeadroom()) return ImageResult::deferred;
      size = cacheReady ? readCache(path, data) : 0;
      bounds = size ? decode(canvas, data, size, true, 512) : 0;
      hit = bounds != 0;
      if (!hit) {
        lastDownload = millis();
        size = fetch(original, data, imageLimit, control, revision);
        if (!canContinue(control, revision) || (size && !hasHeadroom()))
          return ImageResult::deferred;
        bounds = size ? decode(canvas, data, size, true, 512) : 0;
      }
    }
    if (!bounds) {
      diagnostics(album ? "album unavailable" : "logo unavailable", size, started);
      return ImageResult::unavailable;
    }
  }
  if (control.revision.load() != revision) return ImageResult::deferred;
  auto& display = M5.Display;
  const int left = (display.width() - side) / 2;
  display.fillRect(0, 0, left, side, TFT_BLACK);
  display.fillRect(left + side, 0, display.width() - left - side, side, TFT_BLACK);
  canvas.pushSprite(left, 0);
  display.waitDMA();
  if (control.revision.load() == revision) control.bounds.store(bounds);
  bool saved = false;
  if (!hit && cacheReady && control.revision.load() == revision && hasHeadroom()) {
    if (!SD.exists(path) || SD.remove(path)) saved = saveCache(path, data, size);
  }
  Serial.printf("[ART] %s cache_hit=%d saved=%d fit=%ux%u\n",
                album ? "album" : "logo", hit, saved, bounds >> 16, bounds & 0xffff);
  diagnostics("render", size, started);
  return ImageResult::shown;
}
} // namespace

void serviceArtwork(const char* streamUrl, ArtworkControl& control, uint32_t revision,
                    void (*drawName)(unsigned), unsigned station) {
  static M5Canvas canvas(&M5.Display);
  static uint8_t* data = nullptr;
  static bool cacheReady = false;
  static bool initialized = false;
  static uint32_t displayedRevision = UINT32_MAX;
  static uint32_t lastMeta = 0, lastDownload = millis() - 3000;
  static uint32_t lastAlbumFailure = millis() - 30000, lastLogoFailure = millis() - 30000;
  static char wantedArt[artRouteSize] = {}, displayedArt[artRouteSize] = {};
  static bool logoShown = false;
  if (displayedRevision != revision) {
    displayedRevision = revision;
    wantedArt[0] = displayedArt[0] = '\0';
    logoShown = false;
    lastMeta = millis() - 5000;
    lastAlbumFailure = lastLogoFailure = millis() - 30000;
    control.bounds.store(0);
    drawName(station);
  }

  if (!initialized && hasHeadroom() && canContinue(control, revision)) {
    if (!data) data = static_cast<uint8_t*>(heap_caps_malloc(imageLimit, psramCaps));
    if (!data) return;
    canvas.setColorDepth(16);
    canvas.setPsram(true);
    if (!canvas.createSprite(side, side)) return;
    cacheReady = mountCache();
    initialized = true;
    diagnostics(cacheReady ? "SD ready" : "SD unavailable", 0, millis());
  }
  if (!initialized || control.revision.load() != revision ||
      strncmp(streamUrl, streamPrefix, sizeof(streamPrefix) - 1)) return;
  const char* name = streamUrl + sizeof(streamPrefix) - 1;
  const char* end = strchr(name, '/');
  if (!end || end == name) return;

  const uint32_t now = millis();
  const bool autoMode = !(revision & 1);
  if (autoMode && now - lastMeta >= 5000) {
    // Expire old art even if low memory prevents another metadata request.
    if (now - lastMeta >= 10000) wantedArt[0] = '\0';
    if (canContinue(control, revision) && hasHeadroom()) {
      char route[512];
      const int length = snprintf(route, sizeof(route), "/api/stations/%.*s/now",
                                  int(end - name), name);
      lastMeta = now;
      char fresh[artRouteSize];
      const size_t bytes = length > 0 && size_t(length) < sizeof(route)
          ? fetch(route, data, metadataLimit, control, revision) : 0;
      if (!canContinue(control, revision)) return;
      readArtworkRoute(data, bytes, fresh);
      if (strcmp(wantedArt, fresh)) {
        strcpy(wantedArt, fresh);
        lastAlbumFailure = millis() - 30000;
      }
    }
  }

  if (displayedArt[0] && strcmp(displayedArt, wantedArt)) {
    displayedArt[0] = '\0';
    control.bounds.store(0);
    drawName(station);
  }
  if (displayedArt[0]) return;

  if (wantedArt[0] && millis() - lastAlbumFailure >= 30000) {
    // Give a cached logo a chance to replace cleared art without consuming the
    // download window needed for the wanted album.
    const ImageResult result = showImage(wantedArt, true, cacheReady, canvas, data,
                                         control, revision, lastDownload);
    if (result == ImageResult::shown) {
      strcpy(displayedArt, wantedArt);
      logoShown = false;
      return;
    }
    if (result == ImageResult::unavailable) lastAlbumFailure = millis();
  }
  if (logoShown || millis() - lastLogoFailure < 30000) return;
  char logo[512];
  const int length = snprintf(logo, sizeof(logo), "/api/logo/%.*s?size=128",
                              int(end - name), name);
  if (length <= 0 || size_t(length) >= sizeof(logo)) return;
  const bool pendingAlbum = wantedArt[0] && millis() - lastAlbumFailure >= 30000;
  const ImageResult result = showImage(logo, false, cacheReady, canvas, data,
                                       control, revision, lastDownload, pendingAlbum);
  logoShown = result == ImageResult::shown;
  if (result == ImageResult::unavailable) lastLogoFailure = millis();
}
