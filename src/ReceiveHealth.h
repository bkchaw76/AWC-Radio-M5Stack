#pragma once
#include <stdint.h>
#include <new>
#include <stddef.h>

namespace radioHealth {
// Same lifetime as the radio workers, including bootstrap retries. The
// production allocator verifies both ends and frees a misplaced block.
template<class T,class Client,class Allocate>
bool ensureStream(T*& stream,Client& client,Allocate external){
  if(stream)return true;
  void* storage=external(sizeof(T));
  if(!storage)return false;
  stream=::new(storage) T(client);
  return true;
}
// Decoder-owned. Observe real simultaneous AAC + PCM exhaustion, not just
// low AAC fill. Successful short deliveries must not reset a trickle.
struct Refill {
  bool holding=false,tracking=false;
  uint32_t last=0,window=0,empty=0,began=0;
  unsigned entries=0,lastPause=0;
  bool step(uint32_t now,bool eligible,uint32_t aac,uint32_t pcm,uint32_t target){
    if(holding){
      if(eligible && aac<target)return true;
      holding=false;
      lastPause=now-began;
      tracking=false;
    }
    if(!eligible || aac>=4096 || !tracking || now-last>200){
      tracking=eligible && aac<4096;
      last=window=now;empty=0;
      return false;
    }
    // Cap each observation. A descheduled producer cannot create a long
    // outage from a single empty sample.
    const uint32_t dt=now-last;
    last=now;
    if(!aac && !pcm)empty+=dt>10?10:dt;
    if(now-window>=1000){
      if(empty>=400 && aac<1024 && pcm<2048){
        holding=true;began=now;++entries;
      }
      window=now;empty=0;
    }
    return holding;
  }
};

// At most one requested renewal per episode. The HTTP owner must still
// confirm the same session and a below-target ring before acting.
struct Renewal {
  bool spent=false,healthy=false;
  uint32_t since=0;
  bool step(uint32_t now,bool eligible,const Refill& r,uint32_t fill){
    if(!eligible || r.holding || fill<16384)healthy=false;
    else if(!healthy){healthy=true;since=now;}
    else if(now-since>=60000)spent=false;
    if(!eligible || !r.holding || spent || now-r.began<30000)return false;
    spent=true;
    return true;
  }
};

struct HeapWindow {
  uint32_t last=0,observed=0,flags=0,minimum=UINT32_MAX;
  void sample(uint32_t now,uint32_t low,unsigned activity){
    if(low<minimum){
      minimum=low;observed=now;flags=activity;
    }
    last=now;
  }
};
}
