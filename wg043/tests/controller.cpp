#include <cassert>
#include <cstring>
#include <cstdio>
#include "BtDevices.h"
#include "PageWindow.h"
#include "BtPacing.h"
using namespace radioBt;

static void evidence(){
  LinkEvidence e;
  e.auth=10;
  assert(!strcmp(e.outcome(false,false,false),"peer-down"));
  assert(!e.acceptAcl(hci(4),5000));
  assert(e.acceptAcl(hci(0x104),5130));
  assert(!e.acceptAcl(0,5132) && e.aclAt==5130);
  assert(!strcmp(e.outcome(false,false,false),"page-timeout"));
  assert(!strcmp(e.outcome(true,false,false),"cancel"));
  LinkEvidence ok;
  ok.started(32);
  assert(!ok.sawMedia);
  ok.connected(80);ok.connected(90);
  ok.started(150);ok.started(210);
  assert(ok.sawMedia && ok.startedAt==150 && ok.linkedAt==80);
  assert(ok.acceptAcl(0,211) && ok.sawLink);
}

static void priority(){
  PageWindow w;
  const unsigned dial=0xffffff00u;
  w.begin(dial,60000,1,2,1000);
  assert(!w.releaseReason(dial+50,1,2,false,false,false,-1,false,false));
  assert(!strcmp(w.releaseReason(dial+51,1,2,true,false,false,-1,false,false),"cancel"));
  assert(!strcmp(w.releaseReason(dial+52,1,2,false,true,false,-1,false,false),"wifi"));
  assert(!strcmp(w.releaseReason(dial+53,1,3,false,false,false,-1,false,false),"session"));
  assert(!strcmp(w.releaseReason(dial+54,2,2,false,false,false,-1,false,false),"station"));
  assert(!strcmp(w.releaseReason(dial+55,1,2,false,false,true,-1,false,false),"boundary"));
  assert(!strcmp(w.releaseReason(dial+56,1,2,false,false,false,-1,true,false),"profile-up"));
  assert(!strcmp(w.releaseReason(dial+57,1,2,false,false,false,-1,false,true),"profile-down"));
  assert(!strcmp(w.releaseReason(dial+5130,1,2,false,false,false,4,false,true),"acl"));
  assert(!strcmp(w.releaseReason(dial+5300,1,2,false,false,false,-1,false,false),"guard"));
  assert(w.update(dial+200,57000,1,3,1250,true) && !w.active);
  assert(w.wait(dial+600,true,true,56000));
  assert(PageWindow::draining(dial+5299,dial,true));
  assert(!PageWindow::draining(dial+5300,dial,true));
  assert(!PageWindow::draining(dial+5130,dial,false));
}

static void powerCycle(){
  Policy p;
  Device device;
  device.id.bytes[0]=3;
  p.power(true);p.choose(device);
  assert(p.poll(0,true,true,false)==Op::Connect);
  p.linked(20);
  assert(!p.handoff(true,false) && p.handoff(true,true));
  uint32_t at=0xffffff00u;
  p.gone(at,-1,1999);
  for(unsigned i=0;i<20;++i){
    unsigned wait=(i==0?3000u:i==1?6000u:9000u)+999u;
    assert(p.waiting && p.retryAt-at==wait && p.saved.last==device.id);
    at=p.retryAt;
    assert(p.poll(at-1,true,true,false)==Op::None);
    assert(p.poll(at,false,true,false)==Op::None);
    assert(p.poll(at,true,true,false)==Op::Connect);
    assert(p.poll(at+5130,true,true,false)==Op::None);
    if(i<19){at+=5131;p.gone(at,4,1999);}
  }
  p.linked(at+6200);
  assert(!p.handoff(true,false) && p.handoff(true,true) && p.retries==0);
  p.disconnect();
  assert(!p.handoff(true,true));
  assert(p.poll(at+6500,true,true,true)==Op::Disconnect);
  p.gone(at+6600);
  assert(p.losses==1 && !p.waiting && p.poll(at+36000,true,true,false)==Op::None);
  p.power(true);
  assert(p.poll(at+36001,true,true,false)==Op::Connect);
  p.power(false);
  assert(p.poll(at+36002,true,true,false)==Op::Disconnect);
  p.gone(at+36003,4,42);
  assert(!p.waiting && p.poll(at+66000,true,true,false)==Op::None);
}

int main(){
  evidence();priority();powerCycle();
  BtPacing pacing;
  pacing.beginDecode(true,1,1);pacing.published(20,1);
  pacing.interrupt();pacing.beginDecode(true,1,1);pacing.published(50000,1);
  assert(pacing.gapMs==0);
  pacing.published(50007,1);assert(pacing.gapMs==7);
  puts("PASS WG.04.3 controller milestones, priority release, rollover, recovery and PCM epochs");
}
