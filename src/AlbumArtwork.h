#pragma once

#include "UdpArtwork.h"

#if AWC_UDP_ARTWORK
#include "NowPlaying.h"
#include "wg/Manager.h"
#include "wg/Feed.h"
#include "ArtworkBudget.h"
#include "RadioActivity.h"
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
  const uint8_t* id;
  int fd;
  uint32_t token;
  unsigned path;

  bool current() const { return request.current() && request.artworkEnabled.load() && fd>=0 && path && path==wg02::metadataPath(); }

  const char* blocked(bool opening=false) const {
    if(!current())return "session";
    if(radioHealth::negotiating.load())return "negotiating";
    const auto gate=request.playbackGate(request.station,opening);
    if(gate.reason)return gate.reason;
    if(heap_caps_get_free_size(internalCaps)<(opening?10240:8192) ||
       heap_caps_get_largest_free_block(internalCaps)<(opening?4096:3072))return "heap";
    return nullptr;
  }
  bool safe(bool opening=false) const {return !blocked(opening);}
};

class Client {
 public:
  // Stable storage in UdpMetadata, installed before the display task starts.
  Progress* flow=nullptr;
  uint32_t selectedAt=0,offeredAt=0;
  bool trackingOffer=false;
  M5Canvas* image() {
    return work_ && !work_->hidden && work_->valid(work_->image) ? &work_->canvas : nullptr;
  }

  // Hidden pages still receive playback-selected text. Revalidate even on
  // subsequent hidden ticks, including a transition through an empty cue.
  void hide(bool enabled, unsigned generation, const char* title, const char* artist,const uint8_t* id) {
    if (!work_) return;
    if (!enabled || !id || memcmp(work_->image.id,id,artworkUdp::idSize) || !work_->matches(generation, title, artist)) {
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
    trackingOffer=false;
    if (!work_) return false;
    auto& s = *work_;
    const bool shown = image() != nullptr;
    if (s.active) {
      if (s.stage != Stage::Done || shown) ++cancellations_;
      finish(s);
      if (s.decoded) trace("[ART RESTORE] invalidated gen=%u\n", s.generation);
      s.forget(s.image);
      s.resumeSave = false;
    }
    if (release || sockets_.stopped) {
      s.~Work();
      heap_caps_free(work_);
      ++releases_;
      work_ = nullptr;
    }
    return shown;
  }

  bool update(const Job& job, const char* station, const char* title,
              const char* artist) {
    if (!job.request.current()) return false;
    if (!job.request.artworkEnabled.load() || !job.id || !*title || !*artist || !*station || strlen(station) > 127)
      return cancel(!job.request.artworkEnabled.load());
    if (!configured_) {
      configured_ = true;
      trace("[ART CFG] sd_cache=%u critical_heap=%u shared_socket=%u\n",
            unsigned(AWC_UDP_ARTWORK_SD_CACHE), criticalHeap, 1u);
    }
    if (sockets_.stopped) {
      if (noticePending_) safetyNotice();
      // Keep the displayed image only for the original audible selection.
      if (work_ && (!work_->matches(job.request.stationGeneration, title, artist) || memcmp(work_->image.id,job.id,artworkUdp::idSize)))
        return cancel(true);
      if (work_ && work_->hidden && work_->valid(work_->image)) {
        work_->hidden = false;
        trace("[ART RESTORE] source=psram gen=%u\n", work_->generation);
        return true;
      }
      return false;
    }
    if(!flow)return false;
    if(!trackingOffer){
      offeredAt=millis();trackingOffer=true;
      *flow=Progress{};flow->since=offeredAt;flow->offered=offeredAt-selectedAt;
    }
    if (!work_) {
      const uint32_t tick = millis();
      if (checked_ && uint32_t(tick - checkedAt_) < 250) return false;
      checked_ = true;
      checkedAt_ = tick;
      if (critical(heap_caps_get_minimum_free_size(internalCaps))) return false;
      const char* why=job.blocked();
      if (why || heap_caps_get_free_size(internalCaps) < 10240 ||
          heap_caps_get_largest_free_block(internalCaps) < 4096) {
        flow->defer(why);
        ++deferrals_;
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
    if (!s.matches(job.request.stationGeneration,title,artist) ||
        memcmp(s.image.id,job.id,artworkUdp::idSize)) {
      const bool initial=!s.active;
      if(!initial)offeredAt=now;
      changed=cancel();
      trackingOffer=true;
      if(!initial)*flow=Progress{};
      flow->since=offeredAt;
      flow->offered=offeredAt-selectedAt;
      s.active=true;
      s.generation=job.request.stationGeneration;
      strlcpy(s.title,title,sizeof(s.title));
      strlcpy(s.artist,artist,sizeof(s.artist));
      s.acceptId(s.image,job.id);
      s.token=job.token;
      s.deadline=now+60000;
      s.nextDisk=s.nextPoll=now;
      s.maxWriteUs=s.maxServiceUs=s.writes=0;
      s.pendingDone=s.committed=false;
      s.saved=s.readUs=s.writeUs=s.deferred=0;
      s.low=heap_caps_get_minimum_free_size(internalCaps);
      if(critical(s.low)) return changed;
      s.budget.reset();
      decodeUs_=0;
#if AWC_UDP_ARTWORK_SD_CACHE
      s.stage=Stage::Lookup;
#else
      download(s);
#endif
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
      s.resumeSave = false;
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
        download(s);
      }
      return true;
    }

    flow->stage=unsigned(s.stage);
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
    const bool network = s.stage == Stage::Download;
    if (!due(now,network?s.nextPoll:s.nextDisk)) return changed;
    flow->age=now-flow->since;
    const uint32_t started=micros();
    if(network) s.nextPoll=now+100;
    else s.nextDisk=now+100;
    const unsigned low=heap_caps_get_minimum_free_size(internalCaps);
    if(critical(low)) return changed;
    const bool dipped=low<s.low;
    s.low=low;
    // During download the opening gate below already checks both the
    // audio thresholds and the stricter heap limits. Avoid a duplicate
    // pair of heap walks. Retain the live pre-send safety check.
    const char* why=dipped?"heap":network?
      (!job.current()?"session":radioHealth::negotiating.load()?"negotiating":nullptr):
      job.blocked(s.decoded);
    if(why) {
      flow->defer(why);
      ++s.deferred;++deferrals_;
      s.budget.reset();
      s.nextDisk=s.nextPoll=now+500;
      s.deadline=now+(s.decoded?120000u:60000u);
      report(now,"paused");
      return changed;
    }
    if(due(now,s.deadline)) {
      ++failures_;
      finish(s);
      s.pendingDone=true;
      report(now,"expired");
      return changed;
    }
    if(network) {
      if(s.token!=job.token) {s.token=job.token;download(s);}
      const auto gate=job.request.playbackGate(job.request.station,true);
      // Check current audio and link limits even during credit spacing.
      // A true audio or memory dip invalidates the qualification window.
      const bool remoteGta=job.path!=1 && !job.request.singaporeMetadata;
      if(gate.reason || !wg03::canRequest(gate.compressed,gate.pcm,remoteGta,true)){
        flow->defer(gate.reason?gate.reason:"compressed-buffer");
        ++deferrals_;
        s.budget.reset();
        s.deadline=now+60000;
        s.nextPoll=now+300;
        return changed;
      }
      const unsigned heap=heap_caps_get_free_size(internalCaps);
      const unsigned largest=heap_caps_get_largest_free_block(internalCaps);
      const bool ready=s.budget.ready(now,heap,largest,low);
      if(heap<10240 || largest<4096){
        ++flow->memory;++s.deferred;++deferrals_;
        s.budget.reset();s.nextPoll=now+500;s.deadline=now+60000;
        return changed;
      }
      const bool creditDue=due(now,s.nextCredit);
      if(!flow->grant(creditDue,ready,!creditDue || !ready || wg02::roomForArtwork())){
        s.nextPoll=now+flow->pollDelay(creditDue,ready);
        if(ready && due(now,s.nextCredit)){++deferrals_;s.deadline=now+60000;}
        return changed;
      }
    }

    switch (s.stage) {
      case Stage::Done:
        break;
#if AWC_UDP_ARTWORK_SD_CACHE
      case Stage::Lookup:
      case Stage::Read:
        if (!network) readCache(s);
        break;
#endif
      case Stage::Download:
        if (job.safe()) requestChunk(s,job,now);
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
    radioHealth::mark(radioHealth::Lcd);
    if(flow){flow->lcd=elapsed;flow->age=millis()-flow->since;}
    trace("[ART LCD] region_us=%u t=%u\n", elapsed, unsigned(millis()));
  }

 private:
  enum class Stage { Download, Decode,
#if AWC_UDP_ARTWORK_SD_CACHE
    Lookup, Read, Save,
#endif
    Done };
  struct Work : ArtworkSelection {
    artworkUdp::Assembly image;
    static_assert(side==116 && sourceSide==160,"update JPEG mapping");
    JpegAxis axis;
    M5Canvas canvas{&M5.Display};
    alignas(4) uint16_t pixels[side * side + 2];
    alignas(4) uint8_t jpegPool[3900];
    lgfx::bgr888_t tile[16 * 16];
#if AWC_UDP_ARTWORK_SD_CACHE
    ArtworkCache cache;
#endif
    unsigned readUs = 0, writeUs = 0, deferred = 0;
    uint32_t token = 0, nonce = 0;
    uint32_t nextCredit = 0, nextDisk = 0, nextPoll = 0, deadline = 0;
    unsigned attempts = 0;
    Budget budget;
    unsigned low = 0, maxWriteUs = 0, maxServiceUs = 0, writes = 0;
    bool committed = false, pendingDone = false;
    size_t saved = 0;
    Stage stage = Stage::Done;
    bool resumeSave = false;
    bool fromCache = false;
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
    if (!memory) {++failures_;return false;}
    ++allocations_;
    work_ = new (memory) Work;
    work_->canvas.setColorDepth(16);
    work_->canvas.setBuffer(work_->pixels, side, side, 16);
    return true;
  }

  void finish(Work& s) {
#if AWC_UDP_ARTWORK_SD_CACHE
    s.cache.cancel();
#endif
    s.stage=Stage::Done;
  }

 public:
  // Called by the display owner's bounded receive loop. No separate lease,
  // extra image assembly or socket. A revoked credit cannot cross songs.
  void chunk(const uint8_t* data,size_t length,uint32_t token,uint32_t now) {
    if(!work_ || work_->stage!=Stage::Download || !work_->attempts || work_->token!=token) return;
    auto& s=*work_;
    if(!s.image.accept(data,length,token,s.nonce)) {++rejected_;return;}
    ++received_;
    ++flow->received;
    if(now-flow->last>flow->maxReply)flow->maxReply=now-flow->last;
    s.attempts=0;
    s.nextCredit=now+350;
    if(!s.image.complete()) return;
    if(!s.image.verified()) {++rejected_;++failures_;finish(s);return;}
    s.fromCache=false;
    s.stage=Stage::Decode;
    s.nextDisk=now;
  }
  bool transferring() const {return work_ && work_->stage==Stage::Download;}
  unsigned bytes() const {return work_?sizeof(Work):0;}
  unsigned cacheBytes() const {
#if AWC_UDP_ARTWORK_SD_CACHE
    return work_?sizeof(ArtworkCache):0;
#else
    return 0;
#endif
  }
  unsigned allocations_=0,releases_=0,failures_=0,deferrals_=0;
 private:
  void requestChunk(Work& s,const Job& job,uint32_t now) {
    if(s.attempts>=4) {
      ++failures_;
      finish(s);
      return;
    }
    uint8_t packet[artworkUdp::requestSize] = {'A', 'W', 'R', '1'};
    artworkUdp::write32(packet + 4, s.token);
    memcpy(packet + 8, s.image.id, artworkUdp::idSize);
    artworkUdp::write32(packet + 24, s.nonce);
    packet[28] = uint8_t(s.image.next());
    if(!job.current()) return;
    radioHealth::mark(radioHealth::Download);
    if(!flow->sent)flow->first=now-flow->since;
    ++flow->sent;flow->last=now;
    if(::send(job.fd,packet,sizeof(packet),MSG_DONTWAIT)!=int(sizeof(packet))) ++failures_;
    if(s.attempts++) ++retries_;
    s.nextCredit=now+1100;
  }

  static void download(Work& s) {
    s.image.size=s.image.received=0;
    s.image.expectedCrc=s.image.crc=0;
    s.nonce=esp_random();
    s.attempts=0;
    s.nextCredit=millis();
    s.stage=Stage::Download;
    s.budget.reset();
  }

#if AWC_UDP_ARTWORK_SD_CACHE
  void readCache(Work& s) {
    using Result = ArtworkCache::Result;
    const uint32_t start = micros();
    const unsigned cpu=radioHealth::displayTicks();
    radioHealth::mark(radioHealth::SD);
    const Result result = s.stage == Stage::Read ? s.cache.readBlock(s.image) :
        (displayCacheReady() ? s.cache.lookup(s.image) : Result::Miss);
    const unsigned span=micros()-start;
    flow->readTicks+=radioHealth::displayTicks()-cpu;
    if(span>flow->readPeak)flow->readPeak=span;
    s.readUs+=span;
    vTaskDelay(1);
    s.nextDisk = millis() + 32;
    if (result == Result::More) {
      s.stage = Stage::Read;
      return;
    }
    const bool hit = result == Result::Hit;
    flow->read=s.readUs;flow->hit=hit;
    trace("[ART SD] hit=%u read_us=%u heap=%u min=%u\n", unsigned(hit), s.readUs,
          unsigned(heap_caps_get_free_size(internalCaps)),
          unsigned(heap_caps_get_minimum_free_size(internalCaps)));
    if(!hit) {download(s);return;}
    s.fromCache=true;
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
    const auto* axis=io.work.axis.source;
    for (unsigned y = top; y < bottom; ++y) {
      const auto* row = pixels + (axis[y] - rect->top) * stride;
      for (unsigned x = left; x < right; ++x) *out++ = row[axis[x] - rect->left];
    }
    if (right > left && bottom > top)
      io.work.canvas.pushImage(left, top, right - left, bottom - top, io.work.tile);
    return 1;
  }

  bool decode(Work& s, const Job& job, uint32_t now) {
    const uint32_t started = micros();
    radioHealth::mark(radioHealth::Jpeg);
    const unsigned cpu=radioHealth::displayTicks();
    Decoder io{s, job, 0, now, false};
    lgfxJdec dec{};
    const bool ok = lgfx_jd_prepare(&dec, readJpeg, s.jpegPool, sizeof(s.jpegPool), &io) == JDR_OK &&
                    dec.width == sourceSide && dec.height == sourceSide &&
                    lgfx_jd_decomp(&dec, drawJpeg, 0) == JDR_OK;
    decodeUs_ = micros() - started;
    flow->jpeg=decodeUs_;
    flow->jpegTicks=radioHealth::displayTicks()-cpu;
    trace("[ART JPEG] t=%u elapsed_us=%u bytes=%u cache=%u ok=%u paused=%u\n",
          unsigned(millis()), decodeUs_, unsigned(s.image.size), unsigned(s.fromCache),
          unsigned(ok), unsigned(io.interrupted));
    if (heap_caps_get_minimum_free_size(internalCaps) < criticalHeap) return false;
    if (io.interrupted || (ok && !job.safe())) {
      s.nextDisk = millis() + 500;
      return false;
    }
    if (!ok || !job.current()) {
      ++rejected_;++failures_;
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
    radioHealth::mark(radioHealth::SD);
    if(!s.writes)flow->sdStart=millis();
    const bool writing=s.cache.writingData();
    const uint32_t cpu=radioHealth::displayTicks();
    const uint32_t start = micros();
    const Result result = s.cache.save(s.image, s.saved);
    const uint32_t elapsed = micros() - start;
    s.writeUs += elapsed;
    flow->sdCpu+=radioHealth::displayTicks()-cpu;
    flow->sdSpan=millis()-flow->sdStart;
    flow->sdUs=s.writeUs;
    if(writing)flow->dataUs+=elapsed;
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

  uint32_t checkedAt_ = 0;
  bool checked_ = false;
  SocketBudget sockets_;
  bool configured_ = false, noticePending_ = false;
  Work* work_ = nullptr;
  unsigned received_ = 0, retries_ = 0, cancellations_ = 0, rejected_ = 0, cacheHits_ = 0;
  uint32_t decodeUs_ = 0, lastLog_ = 0;
};
}  // namespace albumArtwork
#endif
