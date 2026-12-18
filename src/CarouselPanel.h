#pragma once
#include "StationCarousel.h"
#include "StationLogo.h"
#include "PeriodicReport.h"
#include <esp_heap_caps.h>
#include <soc/soc_memory_layout.h>
#include <new>
#include <string.h>

namespace carousel {
struct Summary {
  Metrics perf;
  unsigned total=0,freePs=0,internal=0,largest=0,bytes=0,cached=0,missing=0,loadMs=0;
  unsigned timeouts=0,switches=0,selected=0;
};

// The decoder owns selection. Only small value snapshots cross cores.
// No lock spans an SD, LCD, heap, UART or playback operation.
static portMUX_TYPE mux=portMUX_INITIALIZER_UNLOCKED;
struct Channel {
  Selection choice,published;
  Summary summary;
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
    summary=s;
    portEXIT_CRITICAL(&mux);
    ready=true;
  }
  void log(PeriodicReport& out){
    if(!out.idle() || !ready.exchange(false))return;
    portENTER_CRITICAL(&mux);
    const Summary s=summary;
    portEXIT_CRITICAL(&mux);
    const auto& p=s.perf;
    out.printf("[CAROUSEL] timeouts=%u switches=%u selected=%u min_aac=%u min_pcm=%u\n",
      s.timeouts,s.switches,s.selected,p.lowAac==none?0:p.lowAac,p.lowPcm==none?0:p.lowPcm);
    out.printf("[LOGO CACHE] n=%u missing=%u bytes=%u load_ms=%u ps_free_total=%u/%u int_free_max=%u/%u\n",
      s.cached,s.missing,s.bytes,s.loadMs,s.freePs,s.total,s.internal,s.largest);
    out.printf("[UI PERF] frames=%u fps_avg_min=%u/%u us_avg_max=%u/%u skipped=%u\n",
      p.frames,p.elapsed?unsigned(1000ull*p.samples/p.elapsed):0,p.worst?1000/p.worst:0,
      p.frames?unsigned(p.sumUs/p.frames):0,p.maxUs,p.skipped);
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
  static constexpr int rows=32;
  M5Canvas strip{&M5.Display};
  alignas(4) uint16_t pixels[320*rows+2];
  StationLogo spare[2];
  StationLogo* full[2]={&spare[0],&spare[1]};
  unsigned fullId[2]={none,none},fullCount=0;
  Index<Max> index;
  uint16_t* pool=nullptr;
  uint8_t* scratch=nullptr;
  unsigned limit=0,bytes=0,lastLoad=0,checked=none,loadMs=0;
  unsigned lastFrame=0,painted=0,oldHeight=240,summaryAt=0,revisionSent=0;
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
    scratch=static_cast<uint8_t*>(allocate(scratchBytes));
    if(!scratch)return;
    bytes+=scratchBytes;
    uint16_t* buffers[2]={};
    for(unsigned i=0;i<2;++i){
      if(heap_caps_get_free_size(externalCaps)<headroom+fullBytes+3*thumbBytes)break;
      auto* buf=static_cast<uint16_t*>(allocate(fullBytes));
      if(!buf)break;
      buffers[i]=buf;
      ++fullCount;bytes+=fullBytes;
    }
    if(!fullCount){heap_caps_free(scratch);scratch=nullptr;bytes-=scratchBytes;return;}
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
    heap_caps_free(scratch);scratch=nullptr;
    bytes=sizeof(Panel);limit=fullCount=0;
  }
  void store(unsigned id,M5Canvas& image,unsigned centre,unsigned count){
    const int slot=index.reserve(id,limit,centre,count);
    if(slot>=0)thumbnail(static_cast<const uint16_t*>(image.getBuffer()),pool+slot*14400);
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
  void raster(const Source& src,int top,const char* name){
    const Tile tile=src.tile;
    const int left=tile.x-tile.side/2,y0=120-tile.side/2;
    if(y0>=top+rows || y0+tile.side<=top)return;
    if(!src.ptr){
      if(!name || !*name)return;
      strip.setClipRect(left,y0-top,tile.side,tile.side);
      strip.setTextColor(uint16_t(tile.light>200?0xffff:0x9492),uint16_t(0));
      strip.drawString(name,tile.x,120-top);
      strip.clearClipRect();
      return;
    }
    const int x0=left<0?-left:0;
    const int end=left+tile.side>320?320-left:tile.side;
    const int step=(src.width<<16)/tile.side;
    const int begin=top>y0?top:y0;
    const int bottom=top+rows<y0+tile.side?top+rows:y0+tile.side;
    for(int y=begin;y<bottom;++y){
      const auto* in=src.ptr+(((y-y0)*step+step/2)>>16)*src.width;
      auto* out=pixels+(y-top)*320+(left+x0);
      if(tile.side==src.width && tile.light==256){
        memcpy(out,in+x0,(end-x0)*2);
      }else{
        int u=x0*step+step/2;
        for(int x=x0;x<end;++x,u+=step)*out++=shade(in[u>>16],tile.light);
      }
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
    if(showing){dirty=true;showing=wasMoving=false;oldHeight=240;}
  }
  bool paint(const Selection& sel,unsigned now,Health h,unsigned count,
             StationLogo& current,unsigned active,char* const* names){
    const bool moving=sel.moving(now);
    const bool retarget=painted!=sel.revision;
    if(showing && !retarget && !wasMoving)return false;
    if(showing && !retarget && moving && int32_t(now-nextFrame)<0)return false;
    const unsigned start=micros();
    if(!showing){metrics=Metrics{};lastFrame=now;}
    const Pose pose=sel.pose(now);
    const int middle=int(pose.position)-(pose.position<float(int(pose.position))?1:0);
    sourceCount=0;
    unsigned height=0;
    for(int i=middle-1;i<=middle+2;++i)source(layout(i,count,pose),current,active);
    for(unsigned i=0;i<sourceCount;++i){
      const unsigned side=unsigned(sources[i].tile.side);
      if(side>height)height=side;
    }
    // Only the vertical union of the old and new bounds crosses SPI.
    // Each stripe is composed in full before transfer. Never DMA from PSRAM.
    const int span=int(height>oldHeight?height:oldHeight);
    const int bottom=120+(span+1)/2;
    for(int top=120-span/2;top<bottom;top+=rows){
      memset(pixels,0,320*rows*2);
      for(unsigned i=0;i<sourceCount;++i)raster(sources[i],top,names[sources[i].tile.id]);
      const int lines=bottom-top<rows?bottom-top:rows;
      M5.Display.setClipRect(0,top,320,lines);
      strip.pushSprite(0,top);
      M5.Display.waitDMA();
      M5.Display.clearClipRect();
      if(top+rows<bottom)vTaskDelay(1);
    }
    metrics.frame(micros()-start,wasMoving?now-lastFrame:0,h);
    showing=true;wasMoving=moving;painted=sel.revision;oldHeight=height;
    lastFrame=now;nextFrame=now+h.interval();
    dirty=true;
    return true;
  }
  // One bounded SD/cache action per idle pass. Prefer the selected logo,
  // then its neighbours, then the rest of the immutable boot catalogue.
  void preload(unsigned now,const Selection& sel,Health h,unsigned count,
               StationLogo& current,unsigned active,unsigned station,
               const char (*urls)[512],const bool* singapore){
    if(warmed==sel.revision || count<2 || sel.moving(now) || !h.loadSafe() || now-lastLoad<200)return;
    lastLoad=now;
    if(!room())return;
    if(!started){allocateCache(count);seed=dirty=true;return;}
    if(!fullCount || !limit){warmed=sel.revision;return;}
    const unsigned centre=sel.pending && sel.visible?sel.selected:station;
    const unsigned start=millis();
    if(seed && active<count && current.current()){
      store(active,*current.current(),centre,count);
      index.stamps[active]=StationLogo::assetStamp(urls[active]);
      seed=false;dirty=true;loadMs+=millis()-start;
      return;
    }
    if(sel.pending && checked!=sel.revision){
      checked=sel.revision;
      if(centre!=active && (index.find(centre)>=0 || index.missing[centre])){
        const uint64_t stamp=StationLogo::assetStamp(urls[centre]);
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
      if(id==active || index.missing[id])continue;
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
    if(ok && full[dest]->current()){
      fullId[dest]=next;
      store(next,*full[dest]->current(),centre,count);
      index.stamps[next]=StationLogo::assetStamp(urls[next]);
      if(showing && newImage && (next==centre || next==wrap(int(centre)+1,count) ||
                     next==wrap(int(centre)-1,count)))painted=none;
    }else{
      invalidate(next);index.mark(next,true);
    }
    dirty=true;loadMs+=millis()-start;
  }
  void reportIfDue(Channel& channel,const Selection& sel,unsigned now){
    if((!dirty && revisionSent==sel.revision) || sel.moving(now) || now-summaryAt<5000)return;
    revisionSent=sel.revision;
    Summary s;
    s.perf=metrics;s.selected=sel.selected+1;s.timeouts=sel.timeouts;s.switches=sel.switches;
    s.bytes=bytes;s.loadMs=loadMs;s.cached=index.cached();s.missing=index.absent;
    s.freePs=heap_caps_get_free_size(externalCaps);
    s.total=heap_caps_get_total_size(externalCaps);
    s.internal=heap_caps_get_free_size(internalCaps);
    s.largest=heap_caps_get_largest_free_block(internalCaps);
    channel.post(s);dirty=false;summaryAt=now;
  }
};
} // namespace carousel
