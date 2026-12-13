#pragma once

#include "UdpArtwork.h"

#if AWC_UDP_ARTWORK
#include "NowPlaying.h"
#include "ArtworkBudget.h"
#include "ArtworkSelection.h"
#ifndef AWC_UDP_ARTWORK_SD_CACHE
#define AWC_UDP_ARTWORK_SD_CACHE 1
#endif
#if AWC_UDP_ARTWORK_SD_CACHE
#include "StationLogo.h"
#include "ArtworkCache.h"
#endif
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
  M5Canvas* image() {
    return work_ && !work_->hidden && work_->valid(work_->image) ? &work_->canvas : nullptr;
  }

  // Hidden pages still receive playback-selected text. Revalidate even on
  // subsequent hidden ticks, including a transition through an empty cue.
  void hide(bool enabled, unsigned generation, const char* title, const char* artist) {
    if (!work_) return;
    if (!enabled || !work_->matches(generation, title, artist)) {
      cancel(!enabled);
      return;
    }
    auto& s = *work_;
    if (s.hidden) return;
    s.hidden = true;
#if AWC_UDP_ARTWORK_SD_CACHE
    s.resumeSave = s.stage == Stage::Save;
#endif
    finish(s);
    s.pendingDone = false;
    s.budget.reset();
  }

  bool cancel(bool release = false) {
    if (!work_) return false;
    auto& s = *work_;
    const bool shown = image() != nullptr;
    if (s.active) {
      if (s.stage != Stage::Done || shown) ++cancellations_;
      finish(s);
      if (s.decoded) trace("[ART RESTORE] invalidated gen=%u\n", s.generation);
      s.forget(s.image);
      s.cacheMiss = s.resumeSave = false;
    }
    if (release || sockets_.stopped) {
      s.~Work();
      heap_caps_free(work_);
      work_ = nullptr;
    }
    return shown;
  }

  bool update(const Job& job, const char* station, const char* title,
              const char* artist, bool positioned) {
    if (!job.request.current()) return false;
    if (!job.request.artworkEnabled.load() || !*title || !*artist || !*station || strlen(station) > 127)
      return cancel(!job.request.artworkEnabled.load());
    if (!configured_) {
      configured_ = true;
      trace("[ART CFG] sd_cache=%u critical_heap=%u socket_limit=%u\n",
            unsigned(AWC_UDP_ARTWORK_SD_CACHE), criticalHeap, socketLimit);
    }
    if (sockets_.stopped) {
      if (noticePending_) safetyNotice();
      // Keep the displayed image only for the original audible selection.
      if (work_ && !work_->matches(job.request.stationGeneration, title, artist))
        return cancel(true);
      if (work_ && work_->hidden && work_->valid(work_->image)) {
        work_->hidden = false;
        trace("[ART RESTORE] source=psram gen=%u\n", work_->generation);
        return true;
      }
      return false;
    }
    if (!work_) {
      const uint32_t tick = millis();
      if (checked_ && uint32_t(tick - checkedAt_) < 250) return false;
      checked_ = true;
      checkedAt_ = tick;
      if (critical(heap_caps_get_minimum_free_size(internalCaps))) return false;
      if (!job.safe() || heap_caps_get_free_size(internalCaps) < 10240 ||
          heap_caps_get_largest_free_block(internalCaps) < 4096) {
        report(millis(), "open-paused");
        return false;
      }
      trace("[ART MEM] pre-work t=%u heap=%u min=%u largest=%u\n", tick,
            unsigned(heap_caps_get_free_size(internalCaps)),
            unsigned(heap_caps_get_minimum_free_size(internalCaps)),
            unsigned(heap_caps_get_largest_free_block(internalCaps)));
      if (!allocate()) {
        report(millis(), "psram-allocation");
        return false;
      }
    }

    auto& s = *work_;
    bool changed = false;
    const uint32_t now = millis();
    if (!s.matches(job.request.stationGeneration, title, artist)) {
      changed = cancel();
      sockets_.selectSong(job.request.stationGeneration, title, artist);
      s.active = true;
      s.generation = job.request.stationGeneration;
      strlcpy(s.title, title, sizeof(s.title));
      strlcpy(s.artist, artist, sizeof(s.artist));
      s.stage = Stage::AwaitOffer;
      s.deadline = now + 60000;
      s.nextDisk = s.nextPoll = now;
      s.maxWriteUs = s.maxServiceUs = s.writes = 0;
      s.pendingDone = s.committed = false;
      s.saved = s.readUs = s.writeUs = s.deferred = 0;
      s.low = heap_caps_get_minimum_free_size(internalCaps);
      if (critical(s.low)) return changed;
      s.budget.reset();
      decodeUs_ = 0;
    } else if (s.hidden || (s.decoded && !s.valid(s.image))) {
      const auto route = s.resume(s.image, AWC_UDP_ARTWORK_SD_CACHE);
      if (route == ArtworkSelection::Restore::Canvas) {
#if AWC_UDP_ARTWORK_SD_CACHE
        if (s.resumeSave && !due(now, s.deadline)) {
          s.cache.start();
          s.stage = Stage::Save;
          s.nextDisk = now + 1000;
        }
        s.resumeSave = false;
#endif
        trace("[ART RESTORE] source=psram gen=%u\n", s.generation);
        return true;
      }
      // Return before I/O. The normal service path applies every safety
      // check and resumes spectrum servicing before cache or decode work.
      finish(s);
      s.deadline = now + 60000;
      s.nextDisk = s.nextPoll = now;
      s.budget.reset();
      s.cacheMiss = s.resumeSave = false;
      if (route == ArtworkSelection::Restore::Jpeg) {
        s.stage = Stage::Decode;
        trace("[ART RESTORE] source=jpeg gen=%u\n", s.generation);
#if AWC_UDP_ARTWORK_SD_CACHE
      } else if (route == ArtworkSelection::Restore::Cache) {
        s.image.size = s.image.received = 0;
        s.image.expectedCrc = s.image.crc = 0;
        s.stage = Stage::Lookup;
        trace("[ART RESTORE] lookup=sd gen=%u\n", s.generation);
#endif
      } else {
        s.stage = Stage::AwaitOffer;
      }
      return true;
    }

    if (s.stage == Stage::Done) {
      if (uint32_t(now - checkedAt_) >= 1000) {
        checkedAt_ = now;
        if (critical(heap_caps_get_minimum_free_size(internalCaps))) return changed;
      }
      if (s.pendingDone) {
        s.pendingDone = false;
        done(s);
      }
      return changed;
    }
    if (due(now, s.deadline)) {
      finish(s);
      s.pendingDone = true;
      report(now, "expired");
      return changed;
    }

    const bool network = s.stage == Stage::AwaitOffer || s.stage == Stage::Download;
    // No heap walk, RSSI ioctl or recv while waiting for the next operation.
    if (!due(now, network ? s.nextPoll : s.nextDisk)) return changed;
    const uint32_t started = micros();
    if (network) s.nextPoll = now + (s.fd < 0 ? 200 : 80);
    else s.nextDisk = now + 100;

    const unsigned low = heap_caps_get_minimum_free_size(internalCaps);
    if (critical(low)) return changed;
    const bool dipped = low < s.low;
    s.low = low;
    if (dipped || !job.safe(s.decoded)) {
      if (s.decoded) ++s.deferred;
      s.budget.reset();
      if (s.fd >= 0) {
        trace("[ART MEM] pressure reason=%s min=%u attempt=%u\n",
              dipped ? "new-low" : "playback-or-heap", low, sockets_.opens);
        finish(s);
        s.stage = Stage::AwaitOffer;
      }
      s.nextDisk = s.nextPoll = now + 500;
      report(now, "paused");
      return changed;
    }

    if (network) {
      if (s.fd < 0) {
        if (sockets_.opens >= socketLimit) {
          trace("[ART SAFE] socket limit=%u reached for selection\n", socketLimit);
          finish(s);
          s.pendingDone = true;
          return changed;
        }
        if (cooling_ && uint32_t(now - closedAt_) < 2500) return changed;
        cooling_ = false;
        const unsigned heap = heap_caps_get_free_size(internalCaps);
        const unsigned largest = heap_caps_get_largest_free_block(internalCaps);
        if (!s.budget.ready(now, heap, largest, low) || !job.safe(true)) {
          report(now, "socket-wait");
          return changed;
        }
        s.budget.reset();
        // Count socket(), fcntl() and connect() failures as attempts too.
        if (critical(heap_caps_get_minimum_free_size(internalCaps)) || !sockets_.take())
          return changed;
        const bool opened = openSocket(s);
        const unsigned after = heap_caps_get_free_size(internalCaps);
        const unsigned afterMin = heap_caps_get_minimum_free_size(internalCaps);
        if (critical(afterMin)) return changed;
        trace("[ART MEM] open attempt=%u t=%u heap=%u->%u min=%u->%u largest=%u ok=%u\n",
              sockets_.opens, now, heap, after, low, afterMin, unsigned(heap_caps_get_largest_free_block(internalCaps)), unsigned(opened));
        if (!opened || afterMin < low || after < 8192 || !job.safe()) {
          closeSocket(s);
          s.nextPoll = now + 1000;
          return changed;
        }
        s.token = ++token_;
        s.nonce = esp_random();
        s.attempts = 0;
        s.nextSubscribe = s.nextCredit = now;
        s.subscribed = true;
      }
      if (due(now, s.nextSubscribe)) subscribe(s, station, now);
      receive(s, positioned, now);
      if (critical(heap_caps_get_minimum_free_size(internalCaps))) return changed;
    }

    switch (s.stage) {
      case Stage::AwaitOffer:
      case Stage::Done:
        break;
#if AWC_UDP_ARTWORK_SD_CACHE
      case Stage::Lookup:
      case Stage::Read:
        if (!network) readCache(s);
        break;
#endif
      case Stage::Download:
        if (s.offered && due(now, s.nextCredit) && job.safe()) requestChunk(s, now);
        break;
      case Stage::Decode:
        // Let lwIP reclaim buffers before entering the JPEG decoder.
        if (!network) changed = decode(s, job, now) || changed;
        break;
#if AWC_UDP_ARTWORK_SD_CACHE
      case Stage::Save:
        saveCache(s);
        break;
#endif
    }
    if (critical(heap_caps_get_minimum_free_size(internalCaps))) return changed;
    const uint32_t elapsed = micros() - started;
    if (elapsed > s.maxServiceUs) s.maxServiceUs = elapsed;
    if (s.stage == Stage::Done) s.pendingDone = true;
    else if (!changed) report(now, s.decoded ? "visible" : "waiting");
    return changed;
  }

  void displayed(uint32_t elapsed) {
    trace("[ART LCD] region_us=%u t=%u\n", elapsed, unsigned(millis()));
  }

 private:
  enum class Stage { AwaitOffer, Download, Decode,
#if AWC_UDP_ARTWORK_SD_CACHE
    Lookup, Read, Save,
#endif
    Done };
  struct Work : ArtworkSelection {
    artworkUdp::Assembly image;
    M5Canvas canvas{&M5.Display};
    alignas(4) uint16_t pixels[side * side + 2];
    alignas(4) uint8_t jpegPool[3900];
    lgfx::bgr888_t tile[16 * 16];
    uint8_t packet[artworkUdp::packetLimit + 1];
#if AWC_UDP_ARTWORK_SD_CACHE
    ArtworkCache cache;
#endif
    unsigned readUs = 0, writeUs = 0, deferred = 0;
    int fd = -1;
    uint32_t token = 0, nonce = 0, sequence = 0;
    uint32_t nextSubscribe = 0, nextCredit = 0, nextDisk = 0, nextPoll = 0, deadline = 0;
    unsigned attempts = 0;
    Budget budget;
    unsigned low = 0, maxWriteUs = 0, maxServiceUs = 0, writes = 0;
    bool committed = false, pendingDone = false;
    size_t saved = 0;
    Stage stage = Stage::Done;
    bool cacheMiss = false, resumeSave = false;
    bool hasSequence = false, offered = false;
    bool fromCache = false, subscribed = false;
  };

  struct Decoder {
    Work& work;
    const Job& job;
    size_t offset;
    uint32_t lastYield;
    bool interrupted;
  };

  void safetyNotice() {
    noticePending_ = !trace("[ART SAFE] disabled_for_boot min=%u attempt=%u\n",
                            unsigned(heap_caps_get_minimum_free_size(internalCaps)), sockets_.opens);
  }

  bool critical(unsigned low) {
    if (!sockets_.observe(low)) return false;
    safetyNotice();
    if (work_ && work_->valid(work_->image)) {
      finish(*work_);
      work_->pendingDone = false;
    } else {
      cancel(true);
    }
    return true;
  }

  static bool due(uint32_t now, uint32_t target) { return int32_t(now - target) >= 0; }

  bool allocate() {
    void* memory = heap_caps_malloc(sizeof(Work), psramCaps);
    if (!memory) return false;
    work_ = new (memory) Work;
    work_->canvas.setColorDepth(16);
    work_->canvas.setBuffer(work_->pixels, side, side, 16);
    if (!token_) token_ = esp_random();
    return true;
  }

  bool openSocket(Work& s) {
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

  void closeSocket(Work& s) {
    unsubscribe(s);
    if (s.fd < 0) return;
    const unsigned before = heap_caps_get_free_size(internalCaps);
    ::close(s.fd);
    s.fd = -1;
    // AWX1 tombstones live for 24 s. Bound fresh peer creation across
    // retries, rapid page changes and disabling/re-enabling artwork.
    closedAt_ = millis();
    cooling_ = true;
    trace("[ART MEM] close t=%u heap=%u->%u min=%u rx=%u\n", closedAt_, before,
          unsigned(heap_caps_get_free_size(internalCaps)),
          unsigned(heap_caps_get_minimum_free_size(internalCaps)), received_);
  }

  void finish(Work& s) {
    closeSocket(s);
#if AWC_UDP_ARTWORK_SD_CACHE
    s.cache.cancel();
#endif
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
        const bool sameSong =
            artworkUdp::sameText(offer.title, offer.titleSize, s.title, positioned) &&
            artworkUdp::sameText(offer.artist, offer.artistSize, s.artist, positioned);
        const bool matches = sameSong && artworkUdp::validId(offer.id);
        if (sameSong && !matches) {
          // A withdrawn ID cannot be resurrected by a later page return.
          s.acceptId(s.image, offer.id);
          s.cacheMiss = false;
        }
        s.offered = matches && !memcmp(s.image.id, offer.id, artworkUdp::idSize);
        if (s.stage == Stage::Download && !s.offered) {
          ++cancellations_;
          s.stage = Stage::AwaitOffer;
        }
        if (s.stage == Stage::AwaitOffer && matches) {
          const bool tried = s.cacheMiss && s.offered;
          s.cacheMiss = false;
          s.acceptId(s.image, offer.id);
          s.offered = true;
          s.nonce = esp_random();
          s.attempts = 0;
          s.nextCredit = s.nextDisk = now;
#if AWC_UDP_ARTWORK_SD_CACHE
          if (tried) {
            download(s);
            return;
          }
          s.stage = Stage::Lookup;
          s.readUs = 0;
          return;
#else
          (void)tried;
          download(s);
#endif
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
            closeSocket(s);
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

#if AWC_UDP_ARTWORK_SD_CACHE
  void readCache(Work& s) {
    using Result = ArtworkCache::Result;
    const uint32_t start = micros();
    const Result result = s.stage == Stage::Read ? s.cache.readBlock(s.image) :
        (displayCacheReady() ? s.cache.lookup(s.image) : Result::Miss);
    s.readUs += micros() - start;
    vTaskDelay(1);
    s.nextDisk = millis() + 32;
    if (result == Result::More) {
      s.stage = Stage::Read;
      return;
    }
    const bool hit = result == Result::Hit;
    trace("[ART SD] hit=%u read_us=%u heap=%u min=%u\n", unsigned(hit), s.readUs,
          unsigned(heap_caps_get_free_size(internalCaps)),
          unsigned(heap_caps_get_minimum_free_size(internalCaps)));
    if (!hit) {
      download(s);
      if (s.fd < 0) {
        // A retained-ID miss needs a fresh matching offer before any credit.
        s.cacheMiss = true;
        s.stage = Stage::AwaitOffer;
        s.nextPoll = millis();
      }
      return;
    }
    if (s.fd < 0) trace("[ART RESTORE] source=sd gen=%u\n", s.generation);
    s.fromCache = true;
    closeSocket(s);
    s.stage = Stage::Decode;
  }
#endif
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
    if (now - io.lastYield >= 4) {
      // Block for a tick so lower-priority tasks (including IDLE0) can run.
      vTaskDelay(1);
      io.lastYield = millis();
      if (heap_caps_get_minimum_free_size(internalCaps) < criticalHeap || !io.job.safe()) {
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
    trace("[ART JPEG] t=%u elapsed_us=%u bytes=%u cache=%u ok=%u paused=%u\n",
          unsigned(millis()), decodeUs_, unsigned(s.image.size), unsigned(s.fromCache),
          unsigned(ok), unsigned(io.interrupted));
    if (heap_caps_get_minimum_free_size(internalCaps) < criticalHeap) return false;
    if (io.interrupted || (ok && !job.safe())) {
      s.nextDisk = millis() + 500;
      return false;
    }
    if (!ok || !job.current()) {
      ++rejected_;
      finish(s);
      return false;
    }
    s.bindCanvas(s.image);
    s.stage = Stage::Done;
#if AWC_UDP_ARTWORK_SD_CACHE
    if (s.fromCache) {
      ++cacheHits_;
    } else if (s.cache.canSave()) {
      s.cache.start();
      s.stage = Stage::Save;
      s.nextDisk = millis() + 1000;
      s.deadline = millis() + 120000;
    }
#endif
    return true;
  }

#if AWC_UDP_ARTWORK_SD_CACHE
  void saveCache(Work& s) {
    using Result = ArtworkCache::Result;
    const uint32_t start = micros();
    const Result result = s.cache.save(s.image, s.saved);
    const uint32_t elapsed = micros() - start;
    s.writeUs += elapsed;
    if (elapsed > s.maxWriteUs) s.maxWriteUs = elapsed;
    ++s.writes;
    vTaskDelay(1);
    s.nextDisk = millis() + 32;
    if (result == Result::More) return;
    s.committed = result == Result::Saved;
    finish(s);
  }
#endif
  template<typename... Args>
  static bool trace(const char* format, Args... args) {
    char line[120];
    const int n = snprintf(line, sizeof(line), format, args...);
    if (n > 0 && n < int(sizeof(line)) && Serial.availableForWrite() >= n)
      return Serial.write(reinterpret_cast<const uint8_t*>(line), size_t(n)) == size_t(n);
    return false;
  }

  static void done(const Work& s) {
#if AWC_UDP_ARTWORK_SD_CACHE
    if (s.writes || s.deferred)
      trace("[ART SD] ok=%u bytes=%u write_us=%u max_us=%u defer=%u evict=%u\n",
            unsigned(s.committed), unsigned(s.saved), s.writeUs, s.maxWriteUs,
            s.deferred, s.cache.evicted);
#endif
    trace("[ART DONE] shown=%u heap=%u min=%u largest=%u stack_free=%u max_service_us=%u\n",
          unsigned(s.decoded), unsigned(heap_caps_get_free_size(internalCaps)),
          unsigned(heap_caps_get_minimum_free_size(internalCaps)),
          unsigned(heap_caps_get_largest_free_block(internalCaps)),
          unsigned(uxTaskGetStackHighWaterMark(nullptr)), s.maxServiceUs);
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

  uint32_t closedAt_ = 0, checkedAt_ = 0;
  bool cooling_ = false, checked_ = false;
  SocketBudget sockets_;
  bool configured_ = false, noticePending_ = false;
  Work* work_ = nullptr;
  unsigned received_ = 0, retries_ = 0, cancellations_ = 0, rejected_ = 0, cacheHits_ = 0;
  uint32_t decodeUs_ = 0, lastLog_ = 0, token_ = 0;
};
}  // namespace albumArtwork
#endif
