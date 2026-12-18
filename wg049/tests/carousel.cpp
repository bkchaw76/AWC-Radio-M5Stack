#include <cassert>
#include <cstdio>
#include <cmath>
#include "CarouselPanel.h"

using namespace carousel;
static unsigned reads=0;
static unsigned stamp=10;
static constexpr uint16_t color[]={0xf800,0x07e0,0x001f,0xffff,0xffe0};
M5Canvas* StationLogo::current(){return composition.matches(displayTheme::colors().bg)?&canvas:nullptr;}
void StationLogo::bindPreview(uint16_t* p){canvas.setBuffer(p,240,240,16);}
uint64_t StationLogo::assetStamp(const char*){return stamp;}
bool StationLogo::load(const char*,const std::atomic<unsigned>& selected,unsigned id,
                       bool,bool sd,uint8_t* scratch){
  ++reads;
  assert(sd && scratch && id==selected && id<5);
  assert(!M5.Display.open);
  composition.valid=id!=3;
  composition.transparent=true;
  composition.background=displayTheme::colors().bg;
  if(!composition.valid){failure="missing";strcpy(path,"/station-logos/test.png");}
  if(composition.valid){
    auto* p=static_cast<uint16_t*>(canvas.getBuffer());
    std::fill_n(p,57600,swap16(color[id]));
    for(int i=0;i<240*20;++i)p[i]=swap16(composition.background);
  }
  return composition.valid;
}
static void state(){
#if AWC_CAROUSEL_ANIMATION
  Selection s;
  assert(!s.move(0,0,1,1) && !s.pending);
  s.move(0,41,-1,50);
  assert(s.selected==40 && s.pending && s.visible);
  const auto halfway=s.pose(162);
  assert(halfway.position<0 && halfway.position>-1);
  s.move(0,41,1,162);
  assert(std::fabs(s.pose(162).position-41-halfway.position)<0.0001f && !s.selected);
  assert(s.confirm(0,false,3050)==Action::None);
  assert(s.confirm(0,false,3162)==Action::Keep && !s.switches);
  assert(s.confirm(0,false,4000)==Action::None && s.timeouts==1);
  s.move(40,41,1,4500);assert(!s.selected);
  s.hide();assert(!s.visible && s.pending);
  assert(s.confirm(40,false,7499)==Action::None);
  assert(s.confirm(40,false,7500)==Action::Switch && !s.closing && s.switches==1);
  assert(s.confirm(0,false,7501)==Action::None);
  s.move(0,1,1,8000);assert(s.confirm(0,true,11000)==Action::Start);
  s.move(0,3,1,11600);s.cancel();assert(s.confirm(0,true,16000)==Action::None);
  uint32_t start=0xffffff80u;
  s.move(0,5,1,start);
  assert(s.confirm(0,false,start+2999)==Action::None);
  assert(s.confirm(0,false,start+3000)==Action::Switch);
  assert(s.shown(start+3274) && !s.shown(start+3275));
  s.cancel();
  unsigned expected=2;
  for(unsigned i=0;i<500;++i){
    const int dir=i%7<5?1:-1;
    const unsigned now=1000+i*35;
    expected=unsigned((int(expected)+7+dir)%7);
    s.move(2,7,dir,now);
    assert(s.selected==expected && s.last==now && s.pending);
    assert(s.confirm(2,false,now+1)==Action::None);
  }
  assert(s.confirm(2,false,s.last+3000)==(expected==2?Action::Keep:Action::Switch));
  const auto zoom=s.pose(s.last+3100);
  s.move(expected,7,-1,s.last+3100);
  assert(s.pose(s.last).spread==zoom.spread);
  s.cancel();
  s.move(1,5,1,0);
  const auto pose=s.pose(slideMs);
  const auto l=layout(1,5,pose),m=layout(2,5,pose),r=layout(3,5,pose);
  assert(l.x==44 && l.side==72 && l.light==148);
  assert(m.x==160 && m.side==120 && m.light==256);
  assert(r.x==276 && r.side==72 && r.light==148);
  assert(layout(1,5,s.pose(0)).side==240);
  for(unsigned t=0;t<slideMs;++t)assert(layout(2,5,s.pose(t)).side<=120);
  s.move(1,5,-1,500);
  assert(layout(2,5,s.pose(600)).x>160);
#else
  Selection s;
  s.move(0,5,-1,100);
  assert(s.shown(100) && !s.moving(100) && s.pose(100).position==-1);
  s.move(0,5,1,200);
  assert(!s.selected && s.confirm(0,false,3100)==Action::None);
  assert(s.confirm(0,false,3200)==Action::Keep && !s.shown(3200));
  s.move(0,5,1,3300);
  s.hide();assert(s.pending && !s.visible);
  assert(s.confirm(0,false,6300)==Action::Switch && s.switches==1);
#endif
}
static void memory(){
  assert(slots(41,4u<<20,2u<<20)==41 && slots(128,4u<<20,4u<<20)==48);
  assert(slots(41,headroom,4u<<20)==0 && slots(41,4u<<20,thumbBytes*5)==5);
  Index<8> map;
  for(unsigned i=0;i<3;++i)assert(map.reserve(i,3,1,8)==int(i));
  assert(map.reserve(7,3,0,8)==2);
  map.invalidate(7);assert(map.find(7)<0 && map.cached()==2);
  map.mark(6,true);map.mark(6,true);assert(map.absent==1);
  map.clear();assert(map.cached()==0 && !map.absent);
  freePs=headroom;assert(!Panel<5>::create());freePs=4u<<20;
}
static void display(){
  const Health ok{68000,12288,true,false,false},low{6000,512,true,false,false};
  assert(ok.interval()==33 && low.interval()==99 && !low.loadSafe());
  StationLogo mainLogo;
  static uint16_t pixels[57600];
  mainLogo.bindPreview(pixels);
  std::atomic<unsigned> zero{0};
  uint8_t data=0;
  assert(mainLogo.load("",zero,0,false,true,&data));
  StationLogo* active=&mainLogo;
  auto* panel=Panel<5>::create();assert(panel);
  char urls[5][512]{};
  bool sg[5]{};
  char fallback[]="Station";
  char* names[5]={fallback,fallback,fallback,fallback,fallback};
  Channel channel;
  Selection s;
  for(unsigned i=1;i<=14;++i)panel->preload(300*i,s,ok,5,*active,0,0,urls,sg);
  panel->reportIfDue(channel,s,5100);
  assert(channel.summary.cached==4 && channel.summary.missing==1);
  const unsigned before=reads,mem=allocations;
  s.move(0,5,1,5500);
#if AWC_CAROUSEL_ANIMATION
  for(unsigned t=5500;t<5735;t+=33){
    clockMs=t;
    assert(panel->paint(s,t,ok,5,*active,0,names));
    panel->preload(t,s,ok,5,*active,0,0,urls,sg);
  }
  assert(panel->paint(s,5735,ok,5,*active,0,names));
#else
  assert(panel->paint(s,5500,ok,5,*active,0,names));
  assert(!panel->paint(s,5533,ok,5,*active,0,names));
#endif
  assert(lcd[120][160]==swap16(color[1]) && lcd[120][44]==shade(swap16(color[0]),148));
  assert(lcd[120][276]==shade(swap16(color[2]),148));
  assert(lcd[0][0]==0 && allocations==mem && reads==before && !labels);
  assert(!panel->paint(s,5800,ok,5,*active,0,names));
  s.move(0,5,1,6000);lcdRows=drawCalls=0;
  assert(panel->paint(s,6000,ok,5,*active,0,names) && lcdRows==120);
  assert(drawCalls==1 && !M5.Display.open);
#if AWC_CAROUSEL_ANIMATION
  assert(!panel->paint(s,6010,ok,5,*active,0,names));
  assert(panel->paint(s,6240,ok,5,*active,0,names) && labels);
#else
  assert(labels);
#endif
  panel->preload(6300,s,low,5,*active,0,0,urls,sg);assert(reads==before);
  assert(panel->promote(active,0,1) && active!=&mainLogo && active->current());
  assert(panel->promote(active,1,0) && active==&mainLogo);
  panel->reset();assert(!panel->promote(active,0,1));
  panel->reportIfDue(channel,s,11000);
  assert(!channel.summary.cached && !channel.summary.missing);
  assert(channel.summary.perf.phase[Opening].frames==(animate?9u:0u));
  assert(displayTheme::apply(true));
  panel->reset();panel->dismiss();
  assert(!active->current());
  assert(mainLogo.load("",zero,0,false,true,&data));
  s.cancel();const unsigned at=reads;
  for(unsigned i=1;i<=15;++i){
    unsigned prev=reads;
    panel->preload(11000+300*i,s,ok,5,*active,0,0,urls,sg,&channel,names);
    assert(reads<=prev+1);
  }
  assert(reads>at && allocations==mem);
  assert(channel.written==1 && channel.misses[0].id==3);
  assert(!strcmp(channel.misses[0].path,"/station-logos/test.png"));
  assert(!strcmp(channel.misses[0].reason,"missing"));
  panel->reportIfDue(channel,s,16500);
  assert(channel.summary.cache.rebuilt>=4 && channel.summary.cached==4);
  char storage[4096]{};
  PeriodicReport report;report.attach(storage,sizeof(storage));
  channel.log(report);
  assert(!report.idle() && !report.errors && channel.sent==1);
  assert(strstr(storage,"index=3 name=Station reason=missing path=/station-logos/test.png"));
  assert(strstr(storage,"display_stack=2048"));
  s.move(0,5,1,17000);
  unsigned beforePaint=reads;
  assert(panel->paint(s,17240,ok,5,*active,0,names));
  assert(lcd[0][0]==0xffff && lcd[120][160]==swap16(color[1]));
  assert(lcd[85][44]==0xffff && lcd[62][160]==0xffff);
  assert(lcd[120][44]==swap16(0xfb6e));
  s.move(0,5,-1,18000);
  assert(panel->paint(s,18000,low,5,*active,0,names));
  assert(!panel->paint(s,18050,low,5,*active,0,names));
  panel->preload(18450,s,low,5,*active,0,0,urls,sg);
  assert(reads==beforePaint && allocations==mem);
  assert(displayTheme::apply(false));
  panel->reset();
  assert(!panel->promote(active,0,1) && !active->current());
  channel.input.confirm=11;channel.input.reset=3012000;
  channel.activity=3;channel.polled(3077);channel.polled(25);
  assert(channel.pollMax==3077 && channel.worst.reset==3012000 && channel.overlap==3);
  Metrics m;
  m.frame(Opening,0,33000,false,ok);
  m.frame(Opening,33,33000,true,ok);
  m.frame(Static,5000,200000,false,low);
  m.frame(Navigation,9000,40000,false,ok);
  assert(m.phase[Opening].fps()==30 && m.phase[Navigation].fps()==25);
  assert(!m.skipped && m.worst==40 && m.lowPcm==512);
  m.frame(Navigation,9100,40000,true,low);
  assert(m.skipped==2 && m.worst==100);
  for(unsigned k=0;k<=64;++k){
    assert(blend(0xffff,k,0xffff)==0xffff && blend(0,k,0)==0);
  }
}
int main(){
  state();memory();display();
  puts("PASS WG.04.10 themes, timing, memory, timer, retargeting, confirmation, RGB565, clipped strips, cache and pressure");
}
