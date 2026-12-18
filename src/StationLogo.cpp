#include "StationLogo.h"
#include "DisplayTheme.h"

#include <Arduino.h>
#include <M5Unified.h>
#include <SD.h>
#include <SPI.h>
#include <WiFi.h>
#include <esp_heap_caps.h>
#include <lwip/sockets.h>
#include <mbedtls/sha256.h>
#include <soc/soc_memory_layout.h>
#include <algorithm>
#include <memory>

namespace {
constexpr size_t maxLogoBytes = 96 * 1024;
constexpr int logoSide = 240;
constexpr int sdCs = 4;
constexpr char cacheDir[] = "/station-logos";
constexpr char tempPath[] = "/station-logos/pending.tmp";
constexpr uint32_t internalCaps = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
constexpr char streamPrefix[] = "http://192.168.8.8:8088/api/stations/";
const IPAddress server(192, 168, 8, 8);
constexpr uint16_t serverPort = 8088;

bool mountCache() {
  // Core2 shares these SPI signals with the LCD. This task owns both devices
  // and finishes each SD operation before starting any LCD transaction.
  digitalWrite(sdCs, HIGH);
  pinMode(sdCs, OUTPUT);
  SPI.begin(18, 38, 23, sdCs);
  if (!SD.begin(sdCs, SPI, 8000000)) return false;
  if (!SD.exists(cacheDir) && !SD.mkdir(cacheDir)) return false;
  if (SD.exists(tempPath)) SD.remove(tempPath);
  return true;
}

}  // namespace

bool displayCacheReady() {
  static const bool ready = [] {
    const uint32_t start = millis();
    const bool mounted = mountCache();
    Serial.printf("[LOGO] SD ready=%d mount_ms=%u\n", mounted, unsigned(millis() - start));
    return mounted;
  }();
  return ready;
}

// Existing display task is the only SD/SPI owner. Update one ring slot.
bool writeDisplayRecord(const char* path,unsigned offset,const uint8_t* bytes,size_t length){
  File file=SD.open(path,SD.exists(path)?"r+":"w+");
  if(!file)return false;
  const bool ok=file.seek(offset) && file.write(bytes,length)==length;
  file.close();
  return ok;
}

size_t readDisplayCache(const char* path, uint8_t* data, size_t capacity) {
  File file = SD.open(path, FILE_READ);
  if (!file) return 0;
  const size_t size = file.size();
  return size && size <= capacity && file.read(data, size) == size ? size : 0;
}

bool saveDisplayCache(const char* path, const char* temporary,
                      const uint8_t* data, size_t size) {
  if (SD.exists(temporary) && !SD.remove(temporary)) return false;
  File file = SD.open(temporary, FILE_WRITE);
  if (!file) return false;
  const size_t written = file.write(data, size);
  file.flush();
  file.close();
  if (written == size && (!SD.exists(path) || SD.remove(path)) && SD.rename(temporary, path)) return true;
  SD.remove(temporary);
  return false;
}

namespace {
size_t downloadLogo(const char* path, uint8_t* data,
                    const std::atomic<unsigned>& selection, unsigned station) {
  if (WiFi.status() != WL_CONNECTED) return 0;
  WiFiClient client;
  const uint32_t started = millis();
  if (!client.connect(server, serverPort, 750) || selection.load() != station) return 0;
  char request[640];
  const int length = snprintf(request, sizeof(request),
      "GET %s HTTP/1.0\r\nHost: 192.168.8.8:8088\r\nAccept: image/png\r\n"
      "Connection: close\r\n\r\n", path);
  if (length <= 0 || size_t(length) >= sizeof(request) ||
      ::send(client.fd(), request, length, MSG_DONTWAIT) != length) return 0;

  // Accept the original server's length-delimited response. Bound headers,
  // payload, and total elapsed time, including slow or interrupted responses.
  char line[512];
  size_t lineUsed = 0, headers = 0, expected = 0, received = 0;
  bool body = false;
  while (millis() - started < 3000 && selection.load() == station) {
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
      if (!expected) return 0;
      body = true;
    } else if (!strncasecmp(line, "Content-Length:", 15)) {
      char* end = nullptr;
      const unsigned long size = strtoul(line + 15, &end, 10);
      if (expected || !size || size > maxLogoBytes || *end) return 0;
      expected = size;
    } else if (!strncasecmp(line, "Transfer-Encoding:", 18)) {
      return 0;
    }
    lineUsed = 0;
  }
  return 0;
}

using LogoBuffer = std::unique_ptr<uint8_t, decltype(&free)>;
LogoBuffer logoBuffer() {
  return LogoBuffer(static_cast<uint8_t*>(heap_caps_malloc(
      maxLogoBytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)), &free);
}

bool logoHeadroom() {
  return heap_caps_get_free_size(internalCaps) >= 12288 &&
         heap_caps_get_largest_free_block(internalCaps) >= 6144;
}

bool decodeLogo(M5Canvas& canvas, const uint8_t* data, size_t size) {
  static constexpr uint8_t pngHeader[] = {137, 80, 78, 71, 13, 10, 26, 10, 0, 0, 0, 13,
                                          'I', 'H', 'D', 'R'};
  if (size < 33 || memcmp(data, pngHeader, sizeof(pngHeader))) return false;
  const uint32_t width = logoPng::word(data + 16);
  const uint32_t height = logoPng::word(data + 20);
  if (width != logoSide || height != logoSide) return false;
  canvas.fillScreen(displayTheme::colors().bg);
  return canvas.drawPng(data, size, 0, 0, logoSide, logoSide,
                        0, 0, 1.0f, 1.0f, middle_center);
}

bool cacheKey(const char* streamUrl, char (&route)[512],
              char (&path)[sizeof(cacheDir)+64+sizeof(".png")]) {
  // Reuse the AAC catalog's percent-encoded station name in the original
  // firmware's PNG route, including its existing size parameter.
  if (strncmp(streamUrl, streamPrefix, sizeof(streamPrefix) - 1)) return false;
  const char* name = streamUrl + sizeof(streamPrefix) - 1;
  const char* end = strchr(name, '/');
  if (!end || end == name) return false;
  const int routeSize = snprintf(route, sizeof(route), "/api/logo/%.*s?size=240&v=2",
                                 int(end - name), name);
  if (routeSize <= 0 || size_t(routeSize) >= sizeof(route)) return false;
  unsigned char digest[32];
  if (mbedtls_sha256_ret(reinterpret_cast<const unsigned char*>(route), routeSize, digest, 0)) return false;
  static_assert(sizeof(path) == sizeof(cacheDir) + 64 + sizeof(".png"), "Logo cache path");
  const int prefix = snprintf(path, sizeof(path), "%s/", cacheDir);
  for (size_t i = 0; i < sizeof(digest); ++i) {
    snprintf(path + prefix + 2 * i, 3, "%02x", unsigned(digest[i]));
  }
  strcpy(path + prefix + 64, ".png");

  return true;
}
}  // namespace

uint64_t StationLogo::assetStamp(const char* url) {
  char route[512], path[sizeof(cacheDir)+64+sizeof(".png")];
  if (!displayCacheReady() || !cacheKey(url,route,path)) return 0;
  File file = SD.open(path,FILE_READ);
  if (!file) return 0;
  return (uint64_t(uint32_t(file.getLastWrite()))<<32) | uint32_t(file.size());
}

void StationLogo::bindPreview(uint16_t* pixels) {
  canvas.setColorDepth(16);
  canvas.setBuffer(pixels,logoSide,logoSide,16);
}

void showStationLogo(M5Canvas& canvas) {
  auto& display = M5.Display;
  display.fillRect(0, 0, 40, logoSide, displayTheme::colors().bg);
  display.fillRect(280, 0, 40, logoSide, displayTheme::colors().bg);
  canvas.pushSprite(40, 0);
  display.waitDMA();
}

M5Canvas* StationLogo::current() {
  return composition.matches(displayTheme::colors().bg) ? &canvas : nullptr;
}

M5Canvas* StationLogo::image() {
  if (current()) return &canvas;
  if (!path[0] || !logoHeadroom()) return nullptr;
  auto data = logoBuffer();
  if (!data) return nullptr;
  const size_t size = readDisplayCache(path, data.get(), maxLogoBytes);
  if (!size || !logoHeadroom()) return nullptr; // Old canvas still usable on return.
  composition.valid = false; // A failed decoder may have overwritten part of it.
  const bool ok = decodeLogo(canvas, data.get(), size);
  canvas.releasePngMemory();
  if (!ok) return nullptr;
  composition.decoded(data.get(), size, displayTheme::colors().bg, true);
  return &canvas;
}

bool StationLogo::load(const char* streamUrl,
                       const std::atomic<unsigned>& selection, unsigned station,
                       bool singapore, bool localOnly, uint8_t* scratch) {
  composition.valid = false;
  path[0] = 0;
  sdUs=pngUs=0;
  failure="SD unavailable or superseded";
  const uint32_t started = millis();
  const size_t heapBefore = heap_caps_get_free_size(internalCaps);
  if (!displayCacheReady() || selection.load() != station) return false;

  char route[512];
  failure="unmapped URL";
  if (!cacheKey(streamUrl, route, path)) return false;
  failure="memory";

  auto owned = scratch ? LogoBuffer(nullptr,&free) : logoBuffer();
  uint8_t* bytes = scratch ? scratch : owned.get();
  if (!bytes) return false;
  if (!canvas.getBuffer()) {
    canvas.setColorDepth(16);
    canvas.setPsram(true);
    if (!canvas.createSprite(logoSide, logoSide)) return false;
    if (!esp_ptr_external_ram(canvas.getBuffer())) {
      canvas.deleteSprite();
      return false;
    }
  }
  const uint32_t readStarted = millis();
  const uint32_t ioStart=micros();
  size_t size=0;
  if(scratch){
    File file=SD.open(path,FILE_READ);
    if(!file)failure=SD.exists(path)?"open failed":"missing";
    else {
      const size_t length=file.size();
      if(!length)failure="empty";
      else if(length>maxLogoBytes)failure="over 96 KiB";
      else if(file.read(bytes,length)!=length)failure="short SD read";
      else size=length;
      file.close();
    }
  }else size=readDisplayCache(path,bytes,maxLogoBytes);
  sdUs=micros()-ioStart;
  const uint32_t sdReadMs = millis() - readStarted;
  const uint32_t pngStart=micros();
  const bool hit = size && decodeLogo(canvas, bytes, size);
  pngUs=size?micros()-pngStart:0;
  if(size && !hit){
    if(size<33 || logoPng::word(bytes)!=0x89504e47u)failure="invalid PNG";
    else if(logoPng::word(bytes+16)!=logoSide || logoPng::word(bytes+20)!=logoSide)
      failure="unsupported dimensions";
    else failure="PNG decode failed";
  }
  bool decoded = hit;
  bool saved = false;
  uint32_t downloadMs = 0, sdWriteMs = 0;
  if (!localOnly && !hit && !singapore && selection.load() == station && logoHeadroom()) {
    const uint32_t start = millis();
    size = downloadLogo(route, bytes, selection, station);
    downloadMs = millis() - start;
    decoded = size && selection.load() == station && decodeLogo(canvas, bytes, size);
    if (decoded && selection.load() == station) {
      const uint32_t writeStarted = millis();
      saved = saveDisplayCache(path, tempPath, bytes, size);
      sdWriteMs = millis() - writeStarted;
    }
  }
  canvas.releasePngMemory();
  if (!scratch) Serial.printf("[LOGO] station=%u hit=%d decoded=%d saved=%d bytes=%u total_ms=%u "
                "sd_read_ms=%u http_ms=%u sd_write_ms=%u "
                "internal_before=%u internal_free=%u internal_min=%u internal_largest=%u stack_free=%u\n",
                station, hit, decoded, saved, unsigned(size), unsigned(millis() - started),
                unsigned(sdReadMs), unsigned(downloadMs), unsigned(sdWriteMs),
                unsigned(heapBefore), unsigned(heap_caps_get_free_size(internalCaps)),
                unsigned(heap_caps_get_minimum_free_size(internalCaps)),
                unsigned(heap_caps_get_largest_free_block(internalCaps)),
                unsigned(uxTaskGetStackHighWaterMark(nullptr)));
  if (!decoded || selection.load() != station) return false;
  if (!hit && !saved) path[0] = 0; // Never reload an older file after a failed commit.
  failure=nullptr;
  composition.decoded(bytes, size, displayTheme::colors().bg, singapore);
  return true;
}
