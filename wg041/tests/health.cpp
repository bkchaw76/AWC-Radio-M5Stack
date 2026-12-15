#include <cassert>
#include <initializer_list>
#include <cstring>
#include <cstdio>
#include "BtDevices.h"
#include "ArtworkBudget.h"
#include "ReceiveHealth.h"

using namespace radioBt;

static Device speaker(){
  Device d;
  d.id.bytes[0]=2;
  d.id.bytes[5]=3;
  return d;
}

static void links(){
  assert(hci(0x104)==4 && hci(0x100)==0 && hci(0)==-1);
  LinkEvidence e;
  assert(!strcmp(e.outcome(false,false,false),"no-acl-status"));
  e.acl=4;
  assert(!strcmp(e.outcome(false,false,false),"page-timeout"));
  assert(!strcmp(e.outcome(true,true,false),"app-timeout"));
  assert(!strcmp(e.outcome(true,false,false),"cancel"));
  e.acl=0x0e;
  assert(!strcmp(e.outcome(false,false,false),"remote-reject"));
  e.acl=0;e.reason=0x13;
  assert(!strcmp(e.outcome(false,false,true),"remote-close"));
  e.auth=1;
  assert(!strcmp(e.outcome(false,false,false),"auth-failed"));

  Policy p;
  p.power(true);
  p.choose(speaker());
  uint32_t at=0xfffff800;
  for(unsigned i=0;i<3;++i){
    assert(p.poll(at,true,true,false)==Op::Connect);
    assert(p.poll(at+5140,true,true,false)==Op::None);
    p.gone(at+5140,4,1801);
    if(i<2){
      at+=5140+(3000u<<i)+801;
      assert(p.waiting && p.retryAt==at);
      assert(p.poll(at-1,true,true,false)==Op::None);
      assert(p.poll(at,true,false,false)==Op::None);
    }
  }
  assert(!p.target.id.valid() && !p.waiting && p.attempts==3);
  assert(!p.saved.count && p.losses==0);
  for(int reason : {0x0d,0x0e,0x0f,-1}){
    p.choose(speaker());assert(p.poll(5,true,true,false)==Op::Connect);
    p.gone(5140,reason);
    assert(!p.target.id.valid() && !p.waiting);
  }
  p.choose(speaker());assert(p.poll(1,true,true,false)==Op::Connect);
  p.gone(5131,4);p.disconnect();
  assert(p.poll(20000,true,true,false)==Op::None);
  p.choose(speaker());assert(p.poll(0,true,true,false)==Op::Connect);
  assert(p.poll(21999,true,true,false)==Op::None);
  assert(p.poll(22000,true,true,false)==Op::Disconnect && p.timedOut);
  p.choose(speaker());
  assert(p.poll(22100,true,true,false)==Op::None);
  p.linked(22101);
  assert(!p.active());
  p.gone(22200);
  for(unsigned i=0;i<20;++i){
    p.choose(speaker());
    assert(p.poll(0,true,true,false)==Op::Connect && !p.timedOut);
    p.linked(6498);
    assert(p.active() && p.poll(7000,true,true,false)==Op::None);
    assert(!p.handoff(true,false) && !p.handoff(false,true) && p.handoff(true,true));
    p.disconnect();
    assert(!p.handoff(true,true));
    assert(p.poll(8000,true,true,false)==Op::Disconnect);
    p.gone(8001);
    assert(!p.losses && p.saved.count==1);
  }
  p.restore();
  at=0;
  for(unsigned i=0;i<12;++i){
    assert(p.poll(at,true,true,false)==Op::Connect);
    p.gone(at+5131,4,999);
    assert(p.waiting && p.retryAt-at-5131<=30999);
    at=p.retryAt;
  }
}

static void starvation(){
  for(unsigned target : {32768u,102400u}){
    radioHealth::Refill r;
    uint32_t t=0xfffffe00;
    for(unsigned i=0;i<500;++i,t+=5)assert(!r.step(t,true,0,8192,target));
    t+=600;
    assert(!r.step(t,true,0,0,target));
    for(unsigned i=0;i<200;++i,t+=5)assert(!r.step(t,true,0,0,target));
    assert(r.step(t,true,0,0,target));
    assert(r.entries==1 && r.step(t+2000,true,target-1,0,target));
    radioHealth::Renewal once;
    assert(!once.step(t+29999,true,r,1));
    assert(once.step(t+30000,true,r,1));
    assert(!once.step(t+90000,true,r,1));
    assert(!once.step(t+90001,false,r,1));
    assert(!r.step(t+3000,true,target,0,target) && r.lastPause==3000);
    assert(!once.step(t+90010,true,r,target));
    assert(!once.step(t+150010,true,r,target) && !once.spent);
    t+=3010;
    for(unsigned i=0;i<220;++i,t+=5)r.step(t,true,(i%10<4)?512:0,0,target);
    assert(r.holding && r.entries==2);
    // Offline, changed session, stopped, media waiting or output handoff.
    assert(!r.step(t,false,1,0,target));
    for(unsigned i=0;i<500;++i,t+=5)assert(!r.step(t,false,0,0,target));
    for(unsigned i=0;i<500;++i,t+=5)assert(!r.step(t,true,260000,0,target));
    for(unsigned i=0;i<500;++i,t+=5)assert(!r.step(t,true,i%10?350:0,0,target));
  }
}

static void credits(){
  albumArtwork::Budget b;
  albumArtwork::Progress p;
  for(unsigned t=0;t<=600;t+=100){
    const bool ok=b.ready(t,26100,12600,7820);
    assert(!p.grant(true,ok,false));
  }
  assert(p.queue==1 && b.good==4);
  assert(!p.grant(false,b.ready(650,26100,12600,7820),true));
  assert(p.grant(true,b.ready(700,26100,12600,7820),true));
  assert(!p.grant(true,b.ready(701,10239,12600,7820),true));
  assert(!b.good);
  b.reset();
  for(unsigned t=0;t<=600;t+=200)b.ready(t,26100,12600,7820);
  assert(!b.ready(701,26100,12600,7800));
  assert(!b.ready(1800,26100,12600,7800));
  assert(!b.ready(2000,26100,12600,999));
  p.defer("wifi-signal");p.defer("pcm-buffer");p.defer("compressed-buffer");
  p.defer("negotiating");p.defer("heap");
  assert(p.signal==1 && p.pcm==1 && p.audio==1 && p.bt==1 && p.memory==1);
  radioHealth::HeapWindow w;
  w.sample(1,15000,1);w.sample(251,7820,5);w.sample(520,7820,3);
  assert(w.minimum==7820 && w.observed==251 && w.flags==5);
}

static void allocation(){
  struct Stream{
    int& live;
    explicit Stream(int& count):live(count){++live;}
    ~Stream(){--live;}
  };
  alignas(Stream) unsigned char space[sizeof(Stream)];
  Stream* owner=nullptr;
  int live=0,requests=0;
  auto alloc=[&](size_t n)->void*{
    assert(n==sizeof(Stream));
    return ++requests==1?nullptr:space;
  };
  assert(!radioHealth::ensureStream(owner,live,alloc) && !owner && !live);
  for(int i=0;i<100;++i)assert(radioHealth::ensureStream(owner,live,alloc));
  assert(live==1 && requests==2);
  owner->~Stream();
  assert(!live);
}

int main(){
  allocation();
  links();starvation();credits();
  puts("PASS WG.04.1 HCI outcomes, retries, handoff, refill, heap windows and artwork credits");
}
