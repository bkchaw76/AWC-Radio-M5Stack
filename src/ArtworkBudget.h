#pragma once
#include <stdint.h>
#include <string.h>

namespace albumArtwork {
// Precompute the exact original nearest-neighbour mapping once per
// PSRAM workspace. Never allocate or divide per output pixel.
struct JpegAxis {
  uint8_t source[116];
  JpegAxis(){for(unsigned i=0;i<116;++i)source[i]=uint8_t(i*160/116);}
};
constexpr unsigned criticalHeap = 1024;
constexpr unsigned socketLimit = 3;  // First attempt plus two retries.

// Owned by the display client, independent of the optional PSRAM workspace.
// The key only limits retries. Packet acceptance still compares the full text.
struct SocketBudget {
  uint32_t generation = 0, key = 0;
  unsigned opens = 0;
  bool stopped = false;

  bool observe(unsigned low) {
    if (low < criticalHeap) stopped = true;
    return stopped;
  }

  void selectSong(uint32_t nextGeneration, const char* title, const char* artist) {
    uint32_t hash = 2166136261u;
    for (unsigned field = 0; field < 2; ++field) {
      const char* p = field ? artist : title;
      do { hash = (hash ^ uint8_t(*p)) * 16777619u; } while (*p++);
    }
    if (generation != nextGeneration || key != hash) opens = 0;
    generation = nextGeneration;
    key = hash;
  }

  bool take() {
    if (stopped || opens >= socketLimit) return false;
    ++opens;
    return true;
  }
};

// Four consecutive healthy samples over >=600 ms. A stale observation
// never counts as continuous headroom, including across display stalls.
struct Budget { // Samples qualify memory only. Transfer gates are separate.
  uint32_t sampled = 0, priorMin = 0;
  unsigned good = 0;
  bool seen = false;

  void reset() { good = 0; seen = false; }

  bool ready(uint32_t now, unsigned heap, unsigned largest, unsigned low) {
    if (low < criticalHeap) {
      reset();
      return false;
    }
    const uint32_t gap = now - sampled;
    if (!seen || gap > 500 || low < priorMin || heap < 10240 || largest < 4096)
      good = 0;
    // A credit can fall between samples. Never advance the count early.
    if (seen && gap < 200) return good == 4;
    const bool dipped = seen && low < priorMin;
    sampled = now;
    priorMin = low;
    seen = true;
    if (!dipped && heap >= 10240 && largest >= 4096 && good < 4) ++good;
    return good == 4;
  }
};
// A busy tunnel is an instantaneous veto, never a heap observation.
// Do not reset warm memory history or spend a credit while waiting.
struct Progress {
  unsigned since=0,age=0,offered=0,first=0,sent=0,received=0,maxReply=0,last=0;
  unsigned audio=0,pcm=0,signal=0,queue=0,memory=0,bt=0,other=0,warm=0;
  unsigned sdStart=0,sdSpan=0,sdUs=0,sdCpu=0,dataUs=0,stage=0;
  unsigned jpeg=0,lcd=0,read=0,hit=0,jpegTicks=0,readTicks=0,readPeak=0;
  // A room veto is instantaneous. Retry a qualified, due credit on
  // the next display frame without advancing its nonce or retry count.
  unsigned pollDelay(bool due,bool ready) const {return ready && due?33u:100u;}
  void defer(const char* why){
    if(!why || !strcmp(why,"heap"))++memory;
    else if(!strcmp(why,"wifi-signal"))++signal;
    else if(!strcmp(why,"pcm-buffer") || !strcmp(why,"pcm-sample-stale"))++pcm;
    else if(!strcmp(why,"compressed-buffer") || !strcmp(why,"playback-warmup"))++audio;
    else if(!strcmp(why,"negotiating"))++bt;
    else ++other;
  }
  bool grant(bool due,bool healthy,bool room){
    if(!due)return false;
    if(!healthy){++warm;return false;}
    if(!room){++queue;return false;}
    return true;
  }
};
}  // namespace albumArtwork
