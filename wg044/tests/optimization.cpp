#include <cassert>
#include <cstdio>
#include <cstring>
#include <initializer_list>
#include "PageReserve.h"
#include "BtDevices.h"
#include "ArtworkBudget.h"
#include "SetupModel.h"

using namespace radioBt;

static void measured(PageReserve& g,unsigned now,unsigned pos,unsigned fill,unsigned rate){
  g.sample(now-2000,7,3,true,pos+fill-2*rate,pos-2*rate);
  g.sample(now-1000,7,3,true,pos+fill-rate,pos-rate);
  assert(!g.plan(now-1000,fill));
  g.sample(now,7,3,true,pos+fill,pos);
  assert(g.rate==rate);
}

static void budgets(){
  for(unsigned now:{0xffffff00u,0u,20000u}){
    PageReserve g;
    const unsigned p=0xfffff000u;
    measured(g,now,p,102400,17000);
    assert(!g.plan(now,35000));
    const unsigned ms=g.plan(now,102400);
    assert(g.floor==64774+3188 && ms==1620 && ms<5300);
    assert(102400-((ms+5)*21250/1000)>3*21250);
    assert(!g.plan(now,102400)); // pending
    g.resume(now+1700,p+102400,p+30000);
    g.sample(now+2700,7,3,true,p+102400,p+47000);
    assert(g.recovering && !g.first && !g.plan(now+2700,102400));
    g.sample(now+3700,7,3,true,p+119400,p+64000);
    assert(g.first && g.firstMs==2000 && g.low==55400);
    g.sample(now+4700,7,3,true,p+136400,p+81000);
    assert(!g.plan(now+4700,55400) && g.recovering);
    g.sample(now+5700,7,3,true,p+200400,p+98000);
    assert(g.settled && !g.recovering && g.recoveredMs==4000);
    assert(g.plan(now+5700,102400)>0);
    g.sample(now+5800,8,3,true,100000,0);
    assert(!g.rate && !g.armed && !g.recovering && !g.plan(now+5800,100000));
  }
  PageReserve g;
  measured(g,3000,20000,84000,6144);
  assert(g.plan(3000,84000)==5300 && g.floor==24576+1152);
  g.sample(3200,7,4,true,120000,24000);
  assert(!g.armed && !g.rate);
  g.reset();measured(g,3000,42000,100000,16400);
  assert(!g.plan(4600,100000)); // stale
  g.sample(4000,7,3,true,143000,59000);
  assert(!g.plan(4000,84000)); // delivery deficit
  g.sample(4050,7,3,false,142000,42000);
  assert(!g.sampling && !g.plan(4050,100000));
  g.sample(4100,7,3,true,0,1000);
  assert(!g.sampling);
}

static void teardown(){
  AclFence fence;
  Policy p;
  Device d;
  d.id.bytes[0]=4;
  p.power(true);p.choose(d);
  assert(p.poll(0,true,true,false)==Op::Connect);
  p.linked(1);p.gone(50,-1,500);
  assert(fence.wait(50,true,true,false));
  assert(p.poll(3550,!fence.wait(3550,false,true,false),true,false)==Op::None);
  assert(p.poll(3551,!fence.wait(3551,false,true,true),true,false)==Op::Connect);
  assert(!fence.wait(3800,true,true,true));
  assert(!fence.wait(4000,true,false,false));
  unsigned at=0xfffffe00u;
  assert(fence.wait(at,true,true,false));
  assert(fence.wait(at+5299,false,true,false));
  assert(!fence.wait(at+5300,false,true,false));
}

static int sendLine(LanTrial& trial,const char* text){
  while(*text)assert(!trial.accept(*text++));
  return trial.accept('\n');
}
int main(){
  budgets();teardown();
  LanTrial trial;
  assert(sendLine(trial,"WG044 LAN100")==100 && !trial.accept('\n'));
  assert(sendLine(trial,"WG044 LAN32")==32);
  assert(!sendLine(trial,"WG044 LAN1000") && !sendLine(trial,"LAN100"));
  assert(LanTrial::eligible(false,false,true));
  assert(!LanTrial::eligible(true,false,true) && !LanTrial::eligible(false,true,true));
  assert(!LanTrial::eligible(false,false,false));
  using namespace setupUi;
  assert(step(Item::Link,false,false)==Item::Version && !info(Item::Version));
  assert(step(Item::Version,false,false)==Item::Bluetooth);
  assert(step(Item::Power,true,true)==Item::Link);
  assert(step(Item::Speaker,false,false)==Item::Artwork);
  assert(step(Item::WireGuard,false,false)==Item::Theme);
  assert(firstRow(Item::Link)==0 && firstRow(Item::Version)==1);
  assert(firstRow(Item::Version)+visibleRows==unsigned(Item::Count));
  assert(!strcmp(title(Item::Version),"Firmware version"));
  albumArtwork::JpegAxis axis;
  for(unsigned i=0;i<116;++i)assert(axis.source[i]==i*160/116);
  albumArtwork::Progress art;
  assert(!art.grant(true,true,false) && art.queue==1);
  assert(art.pollDelay(true,true)==33 && art.pollDelay(true,false)==100);
  assert(art.grant(true,true,true));
  puts("PASS WG.04.4 rollover, pause and refill, ACL teardown, trial, Setup and JPEG coordinates");
}
