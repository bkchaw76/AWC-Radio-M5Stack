#pragma once
#include <stdint.h>

#ifndef AWC_CAROUSEL_ANIMATION
#define AWC_CAROUSEL_ANIMATION 1
#endif

namespace carousel {
constexpr bool animate=AWC_CAROUSEL_ANIMATION!=0;
enum Phase : unsigned { Opening,Navigation,Closing,Static,PhaseCount };
constexpr unsigned timeoutMs=3000,slideMs=235,zoomMs=275;
constexpr unsigned thumbBytes=120*120*2, fullBytes=240*240*2+4;
constexpr unsigned headroom=1536*1024, scratchBytes=96*1024;
constexpr unsigned none=~0u;

inline unsigned wrap(int i,unsigned count){
  if(!count)return 0;
  const int slot=i%int(count);
  return unsigned(slot<0?slot+int(count):slot);
}
inline float ease(uint32_t age,uint32_t duration){
  if(age>=duration)return 1;
  const float u=float(age)/float(duration);
  return u*u*(3-2*u);
}
struct Pose { float position,spread; int large; };
struct Tile { unsigned id; int x,side,light; };
inline Tile layout(int slot,unsigned count,Pose pose){
  const float distance=float(slot)-pose.position;
  float d=distance<0?-distance:distance;
  if(d>1)d=1;
  const float focus=1-d;
  const float k=pose.spread;
  // As the centre grows, move neighbours beyond the edges before they overlap.
  const int x=int(160.5f+distance*(210-94*k));
  const int size=int(72.5f+focus*(48+(slot==pose.large?120*(1-k):0)));
  return {wrap(slot,count),x,size,int(256.5f-108*d)};
}
enum class Action : uint8_t { None, Keep, Start, Switch };
struct Selection {
  bool pending=false,visible=false,closing=false,opening=false;
  unsigned selected=0,revision=0,timeouts=0,switches=0;
  uint32_t last=0,zoomStart=0;
  int target=0,large=0;
  float from=0,initialSpread=0;
  bool moving(uint32_t now) const {
    return animate && visible && (closing?now-zoomStart<zoomMs:now-last<slideMs);
  }
  bool shown(uint32_t now) const {return visible && (!closing || moving(now));}
  Pose pose(uint32_t now) const {
    if(!animate)return {float(target),closing?0.0f:1.0f,target};
    if(closing)return {float(target),1-ease(now-zoomStart,zoomMs),target};
    const float u=ease(now-last,slideMs);
    return {from+(float(target)-from)*u,initialSpread+(1-initialSpread)*u,large};
  }
  bool move(unsigned active,unsigned count,int direction,uint32_t now){
    if(!count || !direction)return false;
    const bool resume=shown(now);
    opening=!resume;
    const Pose start=resume?pose(now):Pose{float(active),0,int(active)};
    const int base=pending?int(selected):int(active);
    // Rebase by whole catalogue turns. Fractional travel survives reversals.
    from=resume?start.position+float(base-target):start.position;
    large=resume?start.large+(base-target):start.large;
    initialSpread=start.spread;
    target=base+direction;
    selected=wrap(target,count);
    pending=visible=true;closing=false;last=now;++revision;
    return true;
  }
  void hide(){visible=closing=false;++revision;}
  void cancel(){pending=false;hide();}
  Action confirm(unsigned active,bool stopped,uint32_t now){
    if(!pending || now-last<timeoutMs)return Action::None;
    pending=false;closing=visible;zoomStart=now;++revision;++timeouts;
    if(selected!=active){++switches;return Action::Switch;}
    return stopped?Action::Start:Action::Keep;
  }
};

struct Health {
  unsigned aac,pcm;
  bool stable,stopped,busy;
  bool loadSafe() const {
    return !busy && (stopped || (stable && aac>=24576 && pcm>=3072));
  }
  unsigned interval() const {
    if(busy)return 100;
    if(stopped)return 33;
    if(!stable || aac<12288 || pcm<1536)return 99;
    return aac<24576 || pcm<3072?66:33;
  }
};
inline unsigned slots(unsigned count,unsigned freeBytes,unsigned largest){
  unsigned n=freeBytes>headroom?(freeBytes-headroom)/thumbBytes:0;
  if(n>largest/thumbBytes)n=largest/thumbBytes;
  if(n>count)n=count;
  return n>48?48:n;
}
// Sprite pixels are stored in LCD byte order. Average four RGB565 texels
// before subsampling. Split red/blue from green to prevent channel bleed.
inline uint16_t swap16(uint16_t c){return uint16_t(c>>8 | c<<8);}
inline uint32_t wide(uint16_t p){
  const unsigned c=swap16(p);
  return (c | (c<<16)) & 0x07e0f81fu;
}
inline uint16_t compact(uint32_t c){
  c &= 0x07e0f81fu;
  return swap16(uint16_t(c | c>>16));
}
// LCD-order RGB565. Both palettes use an endpoint background. Inverting
// before and after interpolation preserves pure white antialiased edges.
// Six fractional bits fit between red and blue, allowing one packed multiply.
inline __attribute__((always_inline)) uint16_t blend(uint16_t p,unsigned k,uint16_t bg){
  const unsigned c=swap16(uint16_t(p^bg));
  const unsigned rb=(((c&0xf81fu)*k)>>6)&0xf81fu;
  const unsigned g=(((c&0x07e0u)*k)>>6)&0x07e0u;
  return uint16_t(swap16(uint16_t(rb|g))^bg);
}
inline uint16_t shade(uint16_t p,unsigned brightness){
  return blend(p,(brightness+2)>>2,0);
}
inline void thumbnail(const uint16_t* src,uint16_t* dst){
  for(int y=0;y<120;++y,src+=480)
    for(int x=0;x<240;x+=2)
      *dst++=compact((wide(src[x])+wide(src[x+1])+wide(src[x+240])+wide(src[x+241]))>>2);
}

// One catalogue is immutable for the boot. Missing files are negative
// entries, revisited on a later selection, never in the frame loop.
template<unsigned Max> struct Index {
  unsigned ids[Max]{},used=0,absent=0;
  bool missing[Max]{};
  uint64_t stamps[Max]{};
  void clear(){
    used=absent=0;
    for(unsigned i=0;i<Max;++i){missing[i]=false;stamps[i]=0;}
  }
  int find(unsigned id) const {
    for(unsigned i=0;i<used;++i)if(ids[i]==id)return int(i);
    return -1;
  }
  void mark(unsigned id,bool bad){
    if(missing[id]!=bad){
      if(bad)++absent;else --absent;
      missing[id]=bad;
    }
  }
  int reserve(unsigned id,unsigned limit,unsigned centre,unsigned count){
    if(!limit || !count || id>=count)return -1;
    const int found=find(id);
    if(found>=0)return found;
    for(unsigned i=0;i<used;++i)if(ids[i]==none){ids[i]=id;return int(i);}
    if(used<limit){ids[used]=id;return int(used++);}
    unsigned best=0,rank=0;
    for(unsigned i=0;i<used;++i){
      unsigned d=wrap(int(ids[i])-int(centre),count);
      if(d>count-d)d=count-d;
      if(d>rank){best=i;rank=d;}
    }
    ids[best]=id;
    return int(best);
  }
  unsigned cached() const {
    unsigned total=0;
    for(unsigned i=0;i<used;++i)if(ids[i]!=none)++total;
    return total;
  }
  void invalidate(unsigned id){
    const int i=find(id);
    if(i>=0)ids[i]=none; // Keep pixel slots stable until reused.
    mark(id,false);stamps[id]=0;
  }
};

struct Run {
  unsigned frames=0,elapsed=0;
  unsigned fps() const {return elapsed?unsigned(1000ull*frames/elapsed):0;}
};
struct Metrics {
  Run phase[PhaseCount];
  unsigned frames=0,skipped=0,worst=0,maxUs=0;
  uint64_t sumUs=0;
  unsigned lowAac=none,lowPcm=none;
  unsigned compose=0,lcd=0,dma=0,wait=0,late=0,uiTicks=0,transfers=0;
  unsigned rowsSampled=0,read=0,scale=0,blendUs=0,copy=0;
  unsigned last=0;
  void frame(Phase kind,unsigned begin,unsigned us,bool continuous,Health h,unsigned queuedMs=0){
    ++frames;sumUs+=us;
    if(us>maxUs)maxUs=us;
    const unsigned end=begin+(us+999)/1000;
    Run& run=phase[kind];
    ++run.frames;
    // The first sample includes time queued for the LCD. Later samples span LCD
    // completions. Never charge time parked on the selector to a move.
    if(kind!=Static){
      const unsigned gap=end-(continuous?last:begin-queuedMs);
      run.elapsed+=gap;
      if(gap>worst)worst=gap;
      if(gap>=50)skipped+=(gap+16)/33-1;
    }
    last=end;
    if(!h.stopped){
      if(h.aac<lowAac)lowAac=h.aac;
      if(h.pcm<lowPcm)lowPcm=h.pcm;
    }
  }
};
} // namespace carousel
