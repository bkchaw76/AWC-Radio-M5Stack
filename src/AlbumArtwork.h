#pragma once

#include "UdpArtwork.h"

#if AWC_UDP_ARTWORK
#include "NowPlaying.h"
#include "StationLogo.h"
#include <algorithm>
#include <esp_heap_caps.h>
#include <esp_system.h>
#include <fcntl.h>
#include <lgfx/utility/lgfx_tjpgd.h>
#include <lwip/sockets.h>
#include <new>
#include <stdio.h>
#include <sys/stat.h>
#include <unistd.h>

namespace albumArtwork {
constexpr unsigned sourceSide = 160;
constexpr unsigned side = 116;
constexpr uint32_t internalCaps = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
constexpr uint32_t psramCaps = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;

struct Job {
  const NowPlayingRequest& request;
  void (*spectrum)(void*);
  void* data;

  bool current() const { return request.current() && request.artworkEnabled.load(); }

  bool safe(bool opening = false) const {
    return current() && !request.playbackGate(request.station, opening).reason &&
           heap_caps_get_free_size(internalCaps) >= (opening ? 10240 : 8192) &&
           heap_caps_get_largest_free_block(internalCaps) >= (opening ? 4096 : 3072);
  }
};

class Client {
 public:
  M5Canvas* image() { return work_ && work_->shown ? &work_->canvas : nullptr; }

  bool cancel(bool release = false) {
    if (!work_) return false;
    auto& s = *work_;
    const bool shown = s.shown;
    if (s.active) {
      if (s.stage != Stage::Done || shown) ++cancellations_;
      unsubscribe(s);
      s.active = s.shown = false;
    }
    if (release) {
      closeSocket(s);
      s.~Work();
      heap_caps_free(work_);
      work_ = nullptr;
    }
    return shown;
  }

  bool update(const Job& job, const char* station, const char* title,
              const char* artist, bool positioned) {
    if (!job.current() || !*title || !*artist || !*station || strlen(station) > 127)
      return cancel(!job.request.artworkEnabled.load());
    if (!work_) {
      if (!job.safe(true)) {
        report(millis(), "open-paused");
        return false;
      }
      if (!allocate()) {
        report(millis(), "psram-allocation");
        return false;
      }
    }

    auto& s = *work_;
    bool changed = false;
    const uint32_t now = millis();
    if (!s.active || s.generation != job.request.stationGeneration ||
        strcmp(s.title, title) || strcmp(s.artist, artist)) {
      changed = cancel();
      s.active = true;
      s.generation = job.request.stationGeneration;
      strlcpy(s.title, title, sizeof(s.title));
      strlcpy(s.artist, artist, sizeof(s.artist));
      s.stage = Stage::AwaitOffer;
      s.deadline = now + 60000;
      s.nextDisk = s.nextConnect = now;
    }

    if (s.stage == Stage::Done) {
      if (heap_caps_get_free_size(internalCaps) < 8192 ||
          heap_caps_get_largest_free_block(internalCaps) < 3072) closeSocket(s);
      report(now, "idle");
      return changed;
    }
    if (!job.safe()) {
      // Stop granting credits immediately. Release the lwIP socket and
      // queued datagrams if internal memory falls below the runtime reserve.
      if (heap_caps_get_free_size(internalCaps) < 8192 ||
          heap_caps_get_largest_free_block(internalCaps) < 3072) closeSocket(s);
      report(now, "paused");
      return changed;
    }
    if (due(now, s.deadline)) {
      finish(s);
      report(now, "expired");
      return changed;
    }

    if (s.stage == Stage::AwaitOffer || s.stage == Stage::Download) {
      if (s.fd < 0) {
        if (!job.safe(true) || !due(now, s.nextConnect)) {
          report(now, "socket-wait");
          return changed;
        }
        s.nextConnect = now + 1000;
        if (!openSocket(s)) return changed;
      }
      if (!s.subscribed) {
        s.token = ++token_;
        s.nonce = esp_random();
        s.attempts = 0;
        s.nextSubscribe = s.nextCredit = now;
        s.subscribed = true;
      }
      if (due(now, s.nextSubscribe)) subscribe(s, station, now);
      receive(s, positioned, now);
    }

    switch (s.stage) {
      case Stage::AwaitOffer:
      case Stage::Done:
        break;
      case Stage::Lookup:
        if (due(now, s.nextDisk)) lookup(s, now);
        break;
      case Stage::Read:
        if (due(now, s.nextDisk)) readCache(s, now);
        break;
      case Stage::Download:
        if (s.offered && due(now, s.nextCredit)) requestChunk(s, now);
        break;
      case Stage::Decode:
        if (due(now, s.nextDisk)) changed = decode(s, job, now) || changed;
        break;
      case Stage::SaveStart:
      case Stage::SaveData:
      case Stage::SaveCommit:
        if (job.safe(true) && due(now, s.nextDisk)) saveCache(s, now);
        break;
    }
    report(now, s.shown ? "visible" : "waiting");
    return changed;
  }

 private:
  enum class Stage { AwaitOffer, Lookup, Read, Download, Decode, SaveStart, SaveData, SaveCommit, Done };
  struct Work {
    artworkUdp::Assembly image;
    M5Canvas canvas{&M5.Display};
    alignas(4) uint16_t pixels[side * side + 2];
    alignas(4) uint8_t jpegPool[3900];
    lgfx::bgr888_t tile[16 * 16];
    uint8_t packet[artworkUdp::packetLimit + 1];
    char title[512], artist[512], path[64];
    int fd = -1;
    uint32_t token = 0, nonce = 0, sequence = 0;
    uint32_t nextSubscribe = 0, nextCredit = 0, nextDisk = 0, nextConnect = 0, deadline = 0;
    unsigned generation = 0, attempts = 0;
    size_t saved = 0;
    Stage stage = Stage::Done;
    bool active = false, shown = false, hasSequence = false, offered = false;
    bool fromCache = false, subscribed = false;
  };

  struct Decoder {
    Work& work;
    const Job& job;
    size_t offset;
    uint32_t lastYield;
    bool interrupted;
  };

  static bool due(uint32_t now, uint32_t target) { return int32_t(now - target) >= 0; }
  static constexpr const char* tempPath() { return "/sd/station-logos/udp-art40.tmp"; }

  bool allocate() {
    void* memory = heap_caps_malloc(sizeof(Work), psramCaps);
    if (!memory) return false;
    work_ = new (memory) Work;
    work_->canvas.setColorDepth(16);
    work_->canvas.setBuffer(work_->pixels, side, side, 16);
    if (!token_) token_ = esp_random();
    return true;
  }

  static bool openSocket(Work& s) {
    sockaddr_in peer{};
    peer.sin_family = AF_INET;
    peer.sin_port = htons(8089);
    peer.sin_addr.s_addr = htonl(0xc0a80808u);
    s.fd = ::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s.fd < 0 || ::fcntl(s.fd, F_SETFL, O_NONBLOCK) != 0 ||
        ::connect(s.fd, reinterpret_cast<const sockaddr*>(&peer), sizeof(peer)) != 0) {
      closeSocket(s);
      return false;
    }
    return true;
  }

  static void unsubscribe(Work& s) {
    if (s.fd >= 0 && s.subscribed && heap_caps_get_free_size(internalCaps) >= 8192) {
      uint8_t packet[8] = {'A', 'W', 'X', '1'};
      artworkUdp::write32(packet + 4, s.token);
      ::send(s.fd, packet, sizeof(packet), MSG_DONTWAIT);
    }
    s.hasSequence = s.offered = s.subscribed = false;
  }

  static void closeSocket(Work& s) {
    unsubscribe(s);
    if (s.fd >= 0) ::close(s.fd);
    s.fd = -1;
  }

  static void finish(Work& s) {
    unsubscribe(s);
    s.stage = Stage::Done;
  }

  static void subscribe(Work& s, const char* station, uint32_t now) {
    uint8_t packet[135] = {'A', 'W', 'Q', '2'};
    artworkUdp::write32(packet + 4, s.token);
    const size_t length = strlen(station);
    memcpy(packet + 8, station, length);
    ::send(s.fd, packet, length + 8, MSG_DONTWAIT);
    s.nextSubscribe = now + (s.hasSequence ? 10000 : 2000);
  }

  void receive(Work& s, bool positioned, uint32_t now) {
    for (unsigned i = 0; i < 2; ++i) {
      const int length = ::recv(s.fd, s.packet, sizeof(s.packet), MSG_DONTWAIT);
      if (length <= 0) return;
      artworkUdp::Offer offer{};
      if (artworkUdp::decodeOffer(s.packet, size_t(length), s.token, offer)) {
        if (s.hasSequence && !artworkUdp::newer(offer.sequence, s.sequence)) continue;
        s.sequence = offer.sequence;
        s.hasSequence = true;
        const bool matches = artworkUdp::validId(offer.id) &&
            artworkUdp::sameText(offer.title, offer.titleSize, s.title, positioned) &&
            artworkUdp::sameText(offer.artist, offer.artistSize, s.artist, positioned);
        s.offered = matches && !memcmp(s.image.id, offer.id, artworkUdp::idSize);
        if (s.stage == Stage::Download && !s.offered) {
          ++cancellations_;
          s.stage = Stage::AwaitOffer;
        }
        if (s.stage == Stage::AwaitOffer && matches) {
          s.image.begin(offer.id);
          s.offered = true;
          s.nonce = esp_random();
          s.attempts = 0;
          s.nextCredit = s.nextDisk = now;
          s.stage = Stage::Lookup;
        }
      } else if (s.stage == Stage::Download && s.offered && s.attempts && length >= 4 && !memcmp(s.packet, "AWA1", 4)) {
        if (!s.image.accept(s.packet, size_t(length), s.token, s.nonce)) {
          ++rejected_;
          continue;
        }
        ++received_;
        s.attempts = 0;
        s.nextCredit = now + 300;
        if (s.image.complete()) {
          if (s.image.verified()) {
            unsubscribe(s);
            s.fromCache = false;
            s.stage = Stage::Decode;
            s.nextDisk = now;
          } else {
            ++rejected_;
            finish(s);
            return;
          }
        }
        if (!s.subscribed) return;
      }
    }
  }

  void requestChunk(Work& s, uint32_t now) {
    if (s.attempts >= 4) {
      finish(s);
      return;
    }
    uint8_t packet[artworkUdp::requestSize] = {'A', 'W', 'R', '1'};
    artworkUdp::write32(packet + 4, s.token);
    memcpy(packet + 8, s.image.id, artworkUdp::idSize);
    artworkUdp::write32(packet + 24, s.nonce);
    packet[28] = uint8_t(s.image.next());
    ::send(s.fd, packet, sizeof(packet), MSG_DONTWAIT);
    if (s.attempts++) ++retries_;
    s.nextCredit = now + 1100;
  }

  static void download(Work& s) {
    s.image.size = s.image.received = 0;
    s.image.expectedCrc = s.image.crc = 0;
    s.stage = Stage::Download;
  }

  static void lookup(Work& s, uint32_t now) {
    s.nextDisk = now + 70;
    constexpr char prefix[] = "/sd/station-logos/u";
    constexpr char hex[] = "0123456789abcdef";
    memcpy(s.path, prefix, sizeof(prefix) - 1);
    char* p = s.path + sizeof(prefix) - 1;
    for (const auto c : s.image.id) {
      *p++ = hex[c >> 4];
      *p++ = hex[c & 15];
    }
    memcpy(p, ".bin", 5);
    download(s);
    if (!displayCacheReady()) return;
    const int fd = ::open(s.path, O_RDONLY);
    if (fd < 0) return;
    struct stat info{};
    uint8_t header[4];
    if (::fstat(fd, &info) == 0 && info.st_size >= 8 &&
        size_t(info.st_size) <= artworkUdp::imageLimit + sizeof(header) &&
        ::read(fd, header, sizeof(header)) == sizeof(header)) {
      s.image.size = size_t(info.st_size) - sizeof(header);
      s.image.expectedCrc = artworkUdp::read32(header);
      s.stage = Stage::Read;
    }
    ::close(fd);
  }

  void readCache(Work& s, uint32_t now) {
    s.nextDisk = now + 70;
    const int fd = ::open(s.path, O_RDONLY);
    if (fd < 0) {
      download(s);
      return;
    }
    const size_t offset = s.image.received;
    const size_t count = std::min(artworkUdp::chunkSize, s.image.size - offset);
    const ssize_t n = ::lseek(fd, offset + 4, SEEK_SET) < 0 ? -1 :
                      ::read(fd, s.image.bytes + offset, count);
    ::close(fd);
    if (n != static_cast<ssize_t>(count)) {
      download(s);
      return;
    }
    s.image.append(count);
    if (!s.image.complete()) return;
    if (!s.image.verified()) {
      ++rejected_;
      download(s);
      return;
    }
    s.fromCache = true;
    unsubscribe(s);
    s.stage = Stage::Decode;
  }

  static uint32_t readJpeg(void* arg, uint8_t* dest, uint32_t wanted) {
    auto& io = *static_cast<Decoder*>(arg);
    const auto& image = io.work.image;
    const size_t count = std::min(size_t(wanted), image.size - io.offset);
    if (dest) memcpy(dest, image.bytes + io.offset, count);
    io.offset += count;
    return count;
  }

  static uint32_t drawJpeg(void* arg, void* bitmap, JRECT* rect) {
    auto& io = *static_cast<Decoder*>(arg);
    const uint32_t now = millis();
    if (now - io.lastYield >= 2) {
      io.lastYield = now;
      if (!io.job.safe()) {
        io.interrupted = true;
        return 0;
      }
      if (io.job.spectrum) io.job.spectrum(io.job.data);
    }
    const unsigned left = (rect->left * side + sourceSide - 1) / sourceSide;
    const unsigned top = (rect->top * side + sourceSide - 1) / sourceSide;
    const unsigned right = ((rect->right + 1) * side + sourceSide - 1) / sourceSide;
    const unsigned bottom = ((rect->bottom + 1) * side + sourceSide - 1) / sourceSide;
    const unsigned stride = rect->right - rect->left + 1;
    if (right > side || bottom > side || right < left || bottom < top ||
        (right - left) * (bottom - top) > sizeof(io.work.tile) / sizeof(io.work.tile[0])) return 0;
    auto* pixels = static_cast<const lgfx::bgr888_t*>(bitmap);
    auto* out = io.work.tile;
    for (unsigned y = top; y < bottom; ++y) {
      const auto* row = pixels + (y * sourceSide / side - rect->top) * stride;
      for (unsigned x = left; x < right; ++x) *out++ = row[x * sourceSide / side - rect->left];
    }
    if (right > left && bottom > top)
      io.work.canvas.pushImage(left, top, right - left, bottom - top, io.work.tile);
    return 1;
  }

  bool decode(Work& s, const Job& job, uint32_t now) {
    const uint32_t started = micros();
    Decoder io{s, job, 0, now, false};
    lgfxJdec dec{};
    const bool ok = lgfx_jd_prepare(&dec, readJpeg, s.jpegPool, sizeof(s.jpegPool), &io) == JDR_OK &&
                    dec.width == sourceSide && dec.height == sourceSide &&
                    lgfx_jd_decomp(&dec, drawJpeg, 0) == JDR_OK;
    decodeUs_ = micros() - started;
    if (io.interrupted || (ok && !job.safe())) {
      s.nextDisk = millis() + 500;
      return false;
    }
    if (!ok || !job.current()) {
      ++rejected_;
      finish(s);
      return false;
    }
    s.shown = true;
    s.stage = Stage::Done;
    if (s.fromCache) {
      ++cacheHits_;
    } else {
      s.stage = Stage::SaveStart;
      s.nextDisk = millis() + 150;
    }
    return true;
  }

  static void saveCache(Work& s, uint32_t now) {
    s.nextDisk = now + 100;
    if (s.stage == Stage::SaveCommit) {
      ::unlink(s.path);
      ::rename(tempPath(), s.path);
      finish(s);
      return;
    }
    const bool start = s.stage == Stage::SaveStart;
    if (start && !displayCacheReady()) {
      finish(s);
      return;
    }
    const int fd = ::open(tempPath(), start ? O_WRONLY | O_CREAT | O_TRUNC : O_WRONLY | O_APPEND, 0666);
    if (fd < 0) {
      finish(s);
      return;
    }
    bool ok;
    if (start) {
      uint8_t header[4];
      artworkUdp::write32(header, s.image.expectedCrc);
      ok = ::write(fd, header, sizeof(header)) == sizeof(header);
      s.saved = 0;
      s.stage = Stage::SaveData;
    } else {
      const size_t count = std::min(artworkUdp::chunkSize, s.image.size - s.saved);
      ok = ::write(fd, s.image.bytes + s.saved, count) == static_cast<ssize_t>(count);
      if (ok) s.saved += count;
      if (s.saved == s.image.size) s.stage = Stage::SaveCommit;
    }
    if (::close(fd) != 0 || !ok) finish(s);
  }

  void report(uint32_t now, const char* state) {
    if (now - lastLog_ < 5000 || Serial.availableForWrite() < 100) return;
    char message[128];
    const int n = snprintf(message, sizeof(message),
        "[ART UDP] %s hit=%u rx=%u retry=%u cancel=%u bad=%u jpeg_us=%u heap=%u largest=%u psram=%u\n",
        state, cacheHits_, received_, retries_, cancellations_, rejected_, unsigned(decodeUs_),
        unsigned(heap_caps_get_free_size(internalCaps)), unsigned(heap_caps_get_largest_free_block(internalCaps)),
        unsigned(heap_caps_get_free_size(psramCaps)));
    if (n > 0 && n < int(sizeof(message)) && Serial.availableForWrite() >= n) {
      Serial.write(reinterpret_cast<const uint8_t*>(message), size_t(n));
      lastLog_ = now;
    }
  }

  Work* work_ = nullptr;
  unsigned received_ = 0, retries_ = 0, cancellations_ = 0, rejected_ = 0, cacheHits_ = 0;
  uint32_t decodeUs_ = 0, lastLog_ = 0, token_ = 0;
};
}  // namespace albumArtwork
#endif
