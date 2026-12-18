#pragma once
#include "StationCarousel.h"
#include "StationLogo.h"
#include "DisplayTheme.h"
#include "RadioActivity.h"
#include "PeriodicReport.h"
#include <esp_heap_caps.h>
#include <soc/soc_memory_layout.h>
#include <new>
#include <string.h>

namespace carousel {
struct CacheStats {
  unsigned sd=0,png=0,stamps=0,resets=0,rebuilt=0;
};
struct Summary {
  CacheStats cache;
  Metrics perf;
  unsigned total=0,freePs=0,internal=0,largest=0,bytes=0,cached=0,missing=0,loadMs=0;
  unsigned timeouts=0,switches=0,selected=0,displayStack=0;
};

// The decoder owns selection. Only small value snapshots cross cores.
// No lock spans an SD, LCD, heap, UART or playback operation.
static portMUX_TYPE mux=portMUX_INITIALIZER_UNLOCKED;
struct LoopCost {
  unsigned confirm=0,reset=0,resetOut=0,decode=0,output=0;
};
struct Channel {
  // Only loopTask touches the timing samples. Bits describe work observed
  // in a poll interval, not proof of causality.
  LoopCost input,worst;
  unsigned pollMax=0,overlap=0;
  std::atomic<unsigned> activity{0};
  void polled(unsigned gap){
    const unsigned mask=activity.exchange(0);
    if(gap<=pollMax)return;
    pollMax=gap;worst=input;overlap=mask;
    if(gap>=250)ready=true;
  }
  std::atomic<bool> fresh{false};
  Selection choice,published;
  Summary summary;
  struct Miss {
    unsigned id;
    char path[88],name[64];
    const char* reason;
  };
  Miss misses[4]{};
  std::atomic<unsigned> sent{0},written{0};
  // Single producer (display), single consumer (deferred report formatter).
  bool space() const { return written.load()-sent.load()<4; }
  void missing(unsigned id,const char* name,const StationLogo& logo){
    const unsigned w=written.load();
    if(!space())return;
    auto& m=misses[w%4];
    m.id=id;
    m.reason=logo.failure?logo.failure:"no current canvas";
    snprintf(m.name,sizeof(m.name),"%.63s",name?name:"?");
    snprintf(m.path,sizeof(m.path),"%.87s",logo.expectedPath());
    written.store(w+1);
    ready=true;
  }
  std::atomic<bool> ready{false},stationPaused{false};
  std::atomic<unsigned> pcm{0},sampleAt{0},stableAt{0},sdOnly{none};
  void send(){
    portENTER_CRITICAL(&mux);
    published=choice;
    portEXIT_CRITICAL(&mux);
  }
  Selection read(){
    portENTER_CRITICAL(&mux);
    const Selection result=published;
    portEXIT_CRITICAL(&mux);
    return result;
  }
  void post(const Summary& s){
    portENTER_CRITICAL(&mux);
    summary=s;fresh=true;
    portEXIT_CRITICAL(&mux);
    ready=true;
  }
  void log(PeriodicReport& out){
    if(!out.idle() || !ready.exchange(false))return;
    portENTER_CRITICAL(&mux);
    const Summary s=summary;
    const bool updated=fresh.exchange(false);
    portEXIT_CRITICAL(&mux);
    unsigned pos=sent.load();
    const unsigned end=written.load();
    while(pos!=end){
      const auto& m=misses[pos%4];
      out.printf("[LOGO CACHE] index=%u name=%s reason=%s path=%s\n",m.id,m.name,m.reason,m.path[0]?m.path:"unmapped");
      ++pos;
    }
    sent.store(pos);
    if(pollMax){
      out.printf("[UI PERF] poll_max_ms=%u display_mask=%u us confirm=%u reset/out=%u/%u decode/out=%u/%u\n",
        pollMax,overlap,worst.confirm,worst.reset,worst.resetOut,worst.decode,worst.output);
      pollMax=0;
    }
    if(!updated){out.publishEvent();return;}
    const auto& p=s.perf;
    out.printf("[CAROUSEL] timeouts=%u switches=%u selected=%u min_aac=%u min_pcm=%u\n",
      s.timeouts,s.switches,s.selected,p.lowAac==none?0:p.lowAac,p.lowPcm==none?0:p.lowPcm);
    out.printf("[LOGO CACHE] n=%u missing=%u bytes=%u load_ms=%u ps_free_total=%u/%u int_free_max=%u/%u\n",
      s.cached,s.missing,s.bytes,s.loadMs,s.freePs,s.total,s.internal,s.largest);
    out.printf("[LOGO CACHE] cumulative_ms sd=%u png=%u stat=%u resets=%u rebuilt=%u display_stack=%u\n",
      s.cache.sd,s.cache.png,s.cache.stamps,s.cache.resets,s.cache.rebuilt,s.displayStack);
    if(p.frames){
      const auto& a=p.phase[Opening];const auto& b=p.phase[Navigation];const auto& c=p.phase[Closing];
      const unsigned span=a.elapsed+b.elapsed+c.elapsed;
      out.printf("[UI PERF] anim=%u open/nav/close/static=%u/%u/%u/%u fps=%u/%u/%u avg/min=%u/%u skip=%u\n",
        unsigned(animate),a.frames,b.frames,c.frames,p.phase[Static].frames,a.fps(),b.fps(),c.fps(),
        span?unsigned(1000ull*(a.frames+b.frames+c.frames)/span):0,p.worst?1000/p.worst:0,p.skipped);
      out.printf("[UI PERF] us avg/max=%u/%u compose/lcd/dma=%u/%u/%u stripe_gap_max=%u late_ms=%u tx=%u ui_ticks=%u\n",
        unsigned(p.sumUs/p.frames),p.maxUs,p.compose/p.frames,p.lcd/p.frames,p.dma/p.frames,
        p.wait,p.late,p.transfers,p.uiTicks);
      if(p.rowsSampled)out.printf("[UI PERF] sampled_rows=%u us_total ps_read=%u scale=%u blend=%u ps_write=%u\n",
        p.rowsSampled,p.read,p.scale,p.blendUs,p.copy);
    }
    out.publishEvent();
  }
};

constexpr unsigned externalCaps=MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT;
constexpr unsigned internalCaps=MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT;
inline void* allocate(unsigned size){
  if(heap_caps_get_free_size(externalCaps)<headroom+size)return nullptr;
  void* ptr=heap_caps_malloc(size,externalCaps);
  if(ptr && !esp_ptr_external_ram(ptr)){heap_caps_free(ptr);return nullptr;}
  return ptr;
}
inline bool room(){
  return heap_caps_get_free_size(internalCaps)>=16384 &&
         heap_caps_get_largest_free_block(internalCaps)>=8192 &&
         heap_caps_get_free_size(externalCaps)>=headroom;
}

// All canvas and cache lifetime is the lifetime of awc-logo. No other task
// accesses this object. The catalogue is set up once, before worker creation.
template<unsigned Max> class Panel {
  static constexpr int rows=120;
  static_assert(320*rows*2+4<=scratchBytes,"strip fits decode workspace");
  M5Canvas strip{&M5.Display};
  // LCD and SD are serialized by the display owner. After the DMA fence
  // this same storage can hold the next compressed PNG.
  alignas(4) uint16_t pixels[scratchBytes/2];
  CacheStats cache;
  Phase lastPhase=Static;
  unsigned motionRevision=none;
  int oldLeft=0,oldRight=320;
  void stampTime(const char* url,uint64_t& dest){
    const unsigned start=micros();
    dest=StationLogo::assetStamp(url);
    cache.stamps+=(micros()-start+500)/1000;
  }
  StationLogo spare[2];
  StationLogo* full[2]={&spare[0],&spare[1]};
  unsigned fullId[2]={none,none},fullCount=0;
  Index<Max> index;
  uint16_t* pool=nullptr;
  uint8_t* scratch=reinterpret_cast<uint8_t*>(pixels);
  unsigned limit=0,bytes=0,lastLoad=0,checked=none,loadMs=0;
  unsigned painted=0,oldHeight=240,summaryAt=0,revisionSent=0;
  bool wasMoving=false,dirty=true,started=false,seed=false;
  unsigned warmed=none;
  Metrics metrics;
  struct Source { Tile tile; const uint16_t* ptr; int width; };
  Source sources[4]{};
  unsigned sourceCount=0;
  int fullIndex(unsigned id) const{
    for(unsigned i=0;i<fullCount;++i)if(fullId[i]==id)return int(i);
    return -1;
  }
  void allocateCache(unsigned count){
    started=true;warmed=none;
    const unsigned capacity=slots(count,heap_caps_get_free_size(externalCaps),
                                 heap_caps_get_largest_free_block(externalCaps));
    if(capacity<(count<3?count:3))return;
    uint16_t* buffers[2]={};
    for(unsigned i=0;i<2;++i){
      if(heap_caps_get_free_size(externalCaps)<headroom+fullBytes+3*thumbBytes)break;
      auto* buf=static_cast<uint16_t*>(allocate(fullBytes));
      if(!buf)break;
      buffers[i]=buf;
      ++fullCount;bytes+=fullBytes;
    }
    if(!fullCount)return;
    limit=slots(count,heap_caps_get_free_size(externalCaps),heap_caps_get_largest_free_block(externalCaps));
    while(limit>=(count<3?count:3)){
      pool=static_cast<uint16_t*>(allocate(limit*thumbBytes));
      if(pool){
        for(unsigned i=0;i<fullCount;++i)spare[i].bindPreview(buffers[i]);
        bytes+=limit*thumbBytes;return;
      }
      limit=limit>5?limit/2:0;
    }
    for(unsigned i=0;i<fullCount;++i)heap_caps_free(buffers[i]);
    bytes=sizeof(Panel);limit=fullCount=0;
  }
  void store(unsigned id,M5Canvas& image,unsigned centre,unsigned count){
    const int slot=index.reserve(id,limit,centre,count);
    if(slot>=0)thumbnail(static_cast<const uint16_t*>(image.getBuffer()),pool+slot*14400);
    if(slot>=0 && cache.resets)++cache.rebuilt;
    index.mark(id,false);
  }
  void invalidate(unsigned id){
    index.invalidate(id);
    const int i=fullIndex(id);
    if(i>=0)fullId[i]=none;
  }
  void source(Tile tile,StationLogo& current,unsigned active){
    if(tile.x+tile.side/2<=0 || tile.x-tile.side/2>=320)return;
    const int slot=index.find(tile.id);
    const int hi=fullIndex(tile.id);
    M5Canvas* image=tile.id==active?current.current():hi>=0?full[hi]->current():nullptr;
    auto& entry=sources[sourceCount++];
    entry.tile=tile;
    const bool useFull=image && (tile.side>120 || slot<0);
    entry.width=useFull?240:120;
    entry.ptr=useFull?static_cast<const uint16_t*>(image->getBuffer()):slot>=0?pool+slot*14400:nullptr;
  }
  // The only hot temporary is a 480-byte row on the LCD task's stack.
  // Bulk PSRAM reads/writes replace alternating external halfword accesses.
  // In-place shrinking walks forward. Expansion must walk backwards.
  __attribute__((noinline)) void raster(const Source& src,int top,int lines,const char* name){
    const Tile tile=src.tile;
    const int left=tile.x-tile.side/2,y0=120-tile.side/2;
    if(y0>=top+lines || y0+tile.side<=top)return;
    const auto& palette=displayTheme::colors();
    if(!src.ptr){
      if(!name || !*name || top>128 || top+lines<=112)return;
      strip.setClipRect(left,y0-top,tile.side,tile.side);
      strip.setTextColor(tile.light>200?palette.fg:palette.secondary,palette.bg);
      strip.drawString(name,tile.x,120-top);
      strip.clearClipRect();
      return;
    }
    const int x0=left<0?-left:0;
    const int end=left+tile.side>320?320-left:tile.side;
    const int step=(src.width<<16)/tile.side;
    const int begin=top>y0?top:y0;
    const int bottom=top+lines<y0+tile.side?top+lines:y0+tile.side;
    const unsigned weight=(tile.light+2)>>2;
    const uint16_t bg=swap16(palette.bg);
    const unsigned bytes=(end-x0)*2;
    const auto* image=src.ptr;
    const int width=src.width;
    alignas(4) uint16_t line[240];
    for(int y=begin;y<bottom;++y){
      const auto* in=image+(((y-y0)*step+step/2)>>16)*width;
      auto* out=pixels+(y-top)*320+(left+x0);
      if(tile.side==width && weight==64){
        memcpy(out,in+x0,bytes);
        continue;
      }
      const bool sample=((y-begin)&15)==0;
      unsigned start=sample?micros():0;
      memcpy(line,in,width*2);
      if(sample){const unsigned t=micros();metrics.read+=t-start;start=t;}
      if(tile.side<width){
        int u=x0*step+step/2;
        for(int x=x0;x<end;++x,u+=step)line[x]=line[u>>16];
      }else if(tile.side>width){
        int u=(end-1)*step+step/2;
        for(int x=end-1;x>=x0;--x,u-=step)line[x]=line[u>>16];
      }
      if(sample){const unsigned t=micros();metrics.scale+=t-start;start=t;}
      if(weight!=64){
        for(int x=x0;x<end;++x)line[x]=blend(line[x],weight,bg);
      }
      if(sample){const unsigned t=micros();metrics.blendUs+=t-start;start=t;}
      memcpy(out,line+x0,bytes);
      if(sample){metrics.copy+=micros()-start;++metrics.rowsSampled;}
    }
  }
 public:
  bool showing=false;
  unsigned nextFrame=0;
  static Panel* create(){
    void* raw=allocate(sizeof(Panel));
    if(!raw)return nullptr;
    auto* p=new(raw) Panel;
    p->bytes=sizeof(Panel);
    p->strip.setBuffer(p->pixels,320,rows,16);
    p->strip.setFont(&fonts::Font0);
    p->strip.setTextSize(1);
    p->strip.setTextDatum(middle_center);
    return p;
  }
  void reset(){
    ++cache.resets;cache.rebuilt=0;painted=none;
    index.clear();fullId[0]=fullId[1]=none;
    checked=warmed=none;seed=dirty=true;
  }
  void loaded(unsigned id){
    invalidate(id);warmed=none;seed=dirty=true;
  }
  // Rotate the decoded canvas into the regular logo owner, preserving its
  // transparency metadata and SD filename for Now Playing and theme changes.
  bool promote(StationLogo*& current,unsigned old,unsigned id){
    const int i=fullIndex(id);
    if(i<0 || !full[i]->current())return false;
    auto* prior=current;current=full[i];full[i]=prior;
    fullId[i]=prior->current()?old:none;
    warmed=none;seed=dirty=true;
    return true;
  }
  uint32_t wait(uint32_t now) const{
    if(!showing || !wasMoving)return 120;
    return int32_t(nextFrame-now)>0?nextFrame-now:1;
  }
  void dismiss(){
    if(showing){dirty=true;showing=wasMoving=false;oldHeight=240;oldLeft=0;oldRight=320;}
  }
  bool paint(const Selection& sel,unsigned now,Health h,unsigned count,
             StationLogo& current,unsigned active,char* const* names,Channel* channel=nullptr){
    const bool moving=sel.moving(now);
    const bool retarget=painted!=sel.revision;
    if(showing && !retarget && !wasMoving)return false;
    if(showing && !retarget && moving && int32_t(now-nextFrame)<0)return false;
    const unsigned start=micros();
    if(channel)channel->activity.fetch_or(1);
    const unsigned ticks=radioHealth::displayTicks();
    const bool continuous=showing && wasMoving && !retarget;
    if(continuous && int32_t(now-nextFrame)>0 && now-nextFrame>metrics.late)
      metrics.late=now-nextFrame;
    const bool first=animate && motionRevision!=sel.revision;
    motionRevision=sel.revision;
    const unsigned queued=first?now-(sel.closing?sel.zoomStart:sel.last):0;
    const Phase kind=sel.closing?Closing:
        (moving || continuous || first)?(sel.opening?Opening:Navigation):Static;
    const Pose pose=sel.pose(now);
    const int middle=int(pose.position)-(pose.position<float(int(pose.position))?1:0);
    sourceCount=0;
    unsigned height=0;
    for(int i=middle-1;i<=middle+2;++i)source(layout(i,count,pose),current,active);
    for(unsigned i=0;i<sourceCount;++i){
      const unsigned side=unsigned(sources[i].tile.side);
      if(side>height)height=side;
    }
    int left=320,right=0;
    for(unsigned i=0;i<sourceCount;++i){
      const auto& t=sources[i].tile;
      const int x=t.x-t.side/2;
      if(x<left)left=x;
      if(x+t.side>right)right=x+t.side;
    }
    if(left<0)left=0;
    if(right>320)right=320;
    const int x0=left<oldLeft?left:oldLeft;
    const int x1=right>oldRight?right:oldRight;
    const int span=int(height>oldHeight?height:oldHeight);
    const int bottom=120+(span+1)/2;
    unsigned previous=0;
    // One transaction for normal navigation, at most two for the zoom.
    // Let M5GFX decide how to stage external pixels. Never submit a raw
    // PSRAM DMA descriptor. Close the bus before any SD work or return.
    for(int top=120-span/2;top<bottom;top+=rows){
      const unsigned began=micros();
      if(previous && began-previous>metrics.wait)metrics.wait=began-previous;
      const int lines=bottom-top<rows?bottom-top:rows;
      memset(pixels,displayTheme::colors().bg&255,320*lines*2);
      for(unsigned i=0;i<sourceCount;++i)raster(sources[i],top,lines,names[sources[i].tile.id]);
      const unsigned transfer=micros();
      metrics.compose+=transfer-began;
      M5.Display.setClipRect(x0,top,x1-x0,lines);
      M5.Display.startWrite();
      strip.pushSprite(0,top);
      const unsigned submitted=micros();
      M5.Display.waitDMA();
      M5.Display.endWrite();
      M5.Display.clearClipRect();
      previous=micros();
      metrics.lcd+=submitted-transfer;
      metrics.dma+=previous-submitted;
      ++metrics.transfers;
    }
    if(channel)channel->activity.fetch_or(1);
    metrics.uiTicks+=radioHealth::displayTicks()-ticks;
    metrics.frame(kind,now,micros()-start,continuous && lastPhase==kind,h,queued);
    lastPhase=kind;
    showing=true;wasMoving=moving;painted=sel.revision;oldHeight=height;
    oldLeft=left;oldRight=right;
    nextFrame=now+h.interval();
    dirty=true;
    return true;
  }
  // One bounded SD/cache action per idle pass. Prefer the selected logo,
  // then its neighbours, then the rest of the immutable boot catalogue.
  void preload(unsigned now,const Selection& sel,Health h,unsigned count,
               StationLogo& current,unsigned active,unsigned station,
               const char (*urls)[512],const bool* singapore,Channel* channel=nullptr,char* const* names=nullptr){
    if(warmed==sel.revision || count<2 || sel.moving(now) || !h.loadSafe() || now-lastLoad<200)return;
    lastLoad=now;
    if(!room() || (channel && !channel->space()))return;
    if(wasMoving || (sel.pending && now-sel.last<400))return;
    if(!started){allocateCache(count);seed=dirty=true;return;}
    if(!fullCount || !limit){warmed=sel.revision;return;}
    const unsigned centre=sel.pending && sel.visible?sel.selected:station;
    if(centre>=count)return;
    if(channel)channel->activity.fetch_or(2);
    const unsigned start=millis();
    if(seed && active<count && current.current()){
      store(active,*current.current(),centre,count);
      stampTime(urls[active],index.stamps[active]);
      seed=false;dirty=true;loadMs+=millis()-start;
      return;
    }
    if(sel.pending && checked!=sel.revision){
      checked=sel.revision;
      if(centre!=active && (index.find(centre)>=0 || index.missing[centre])){
        uint64_t stamp;stampTime(urls[centre],stamp);
        if(index.stamps[centre]!=stamp || index.missing[centre]){
          invalidate(centre);painted=none;
        }
        loadMs+=millis()-start;
        return;
      }
    }
    unsigned next=none;
    const unsigned horizon=sel.pending && count>3?3:count;
    for(unsigned i=0;i<horizon;++i){
      const int d=i&1?int((i+1)/2):-int(i/2);
      const unsigned id=wrap(int(centre)+d,count);
      if((id==active && current.current()) || index.missing[id])continue;
      if(index.find(id)<0 && (i<3 || (i<limit && index.cached()<limit))){
        next=id;break;
      }
    }
    // After populating thumbnails, use the spare canvases for a bounded
    // neighbourhood. Never cycle the two slots through three candidates.
    // Prefer the pending full-resolution canvas before speculative warming.
    if(sel.pending && centre!=active && !index.missing[centre] && fullIndex(centre)<0)
      next=centre;
    const unsigned nearA=centre!=active?centre:wrap(int(centre)+1,count);
    const unsigned nearB=centre!=active?wrap(int(centre)+(sel.target>=sel.from?1:-1),count):wrap(int(centre)-1,count);
    if(next==none){
      if(nearA!=active && !index.missing[nearA] && fullIndex(nearA)<0)next=nearA;
      else if(fullCount>1 && nearB!=active && !index.missing[nearB] && fullIndex(nearB)<0)next=nearB;
      else {warmed=sel.revision;return;}
    }
    unsigned dest=(fullCount>1 && (fullId[0]==nearA || fullId[1]==none))?1:0;
    if(fullCount>1 && fullId[1]==nearA)dest=0;
    const bool newImage=index.find(next)<0;
    fullId[dest]=none;
    const std::atomic<unsigned> local{next};
    const bool ok=full[dest]->load(urls[next],local,next,singapore[next],true,scratch);
    if(channel)channel->activity.fetch_or(2);
    cache.sd+=(full[dest]->sdUs+500)/1000;
    cache.png+=(full[dest]->pngUs+500)/1000;
    if(ok && full[dest]->current()){
      fullId[dest]=next;
      store(next,*full[dest]->current(),centre,count);
      stampTime(urls[next],index.stamps[next]);
      if(showing && newImage && (next==centre || next==wrap(int(centre)+1,count) ||
                     next==wrap(int(centre)-1,count)))painted=none;
    }else{
      invalidate(next);index.mark(next,true);
      if(channel)channel->missing(next,names?names[next]:nullptr,*full[dest]);
    }
    dirty=true;loadMs+=millis()-start;
  }
  void reportIfDue(Channel& channel,const Selection& sel,unsigned now){
    if((!dirty && revisionSent==sel.revision) || sel.moving(now) || now-summaryAt<5000)return;
    revisionSent=sel.revision;
    Summary s;
    s.cache=cache;s.perf=metrics;metrics=Metrics{};s.selected=sel.selected+1;s.timeouts=sel.timeouts;s.switches=sel.switches;
    s.bytes=bytes;s.loadMs=loadMs;s.cached=index.cached();s.missing=index.absent;
    s.freePs=heap_caps_get_free_size(externalCaps);
    s.total=heap_caps_get_total_size(externalCaps);
    s.internal=heap_caps_get_free_size(internalCaps);
    s.largest=heap_caps_get_largest_free_block(internalCaps);
    s.displayStack=uxTaskGetStackHighWaterMark(nullptr);
    channel.post(s);dirty=false;summaryAt=now;
  }
};
} // namespace carousel
