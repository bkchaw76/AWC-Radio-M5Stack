#include <cassert>
#include <cstdio>
#include <cstring>
#include <initializer_list>
#include "PageReserve.h"
#include "BtDevices.h"
using namespace radioBt;

struct Stream {
  PageReserve g;
  unsigned t=0xfffff800u,tail=0xffffe000u;
  void tick(unsigned fill,unsigned ms=1000,unsigned bps=17000) {
    t+=ms;tail+=bps*ms/1000;
    g.sample(t,1,3,true,tail+fill,tail);
  }
  void warm(unsigned fill) {
    tick(fill,0);tick(fill);tick(fill);
  }
  void release(unsigned fill){
    g.resume(t,tail+fill,tail);
  }
  void plateau(unsigned fill,unsigned windows){
    for(unsigned i=0;i<windows;++i)tick(fill);
  }
};

static void stale(){
  // Synthetic delivery between the actual n=61 and n=62 observations.
  Stream s;
  auto& g=s.g;
  s.warm(106013);
  assert(g.plan(s.t,106013)>1490 && !strcmp(g.decision,"reserve_ok"));
  s.release(75273);
  s.tick(75273,91);
  assert(g.first && g.firstMs==91);
  s.tick(102934,909);
  assert(!g.plan(s.t,102934) && !strcmp(g.decision,"refill_pending"));
  s.plateau(102934,41);
  s.tick(102934,195);
  assert(s.t-g.releaseAt==42195 && g.low==75273);
  assert(g.expired && !g.recovering && !g.settled && !g.recoveredMs);
  unsigned budget=g.plan(s.t,102934);
  assert(budget>0 && !strcmp(g.decision,"stable_partial"));
  assert(g.debt==3079 && g.floor==71149+3079);
  s.release(80000);
  s.plateau(99000,9);
  unsigned smaller=g.plan(s.t,99000);
  assert(smaller && smaller<budget && g.debt==7013);
  s.release(77000);
  s.plateau(86000,10);
  assert(!g.plan(s.t,86000) && !strcmp(g.decision,"refill_debt"));
  s.plateau(106013,2);
  assert(g.settled && g.recoveredMs && !g.expired && !g.anchor);
  assert(g.plan(s.t,106013)>budget);
  g.cancelUnused();
  assert(!g.armed && !g.recovering);
  // Neither the previous measurement nor its debt follows the station.
  g.sample(s.t+1,1,4,true,122880,0);
  assert(!g.rate && !g.plan(s.t+1,122880));
}

static void protection(){
  Stream s;
  auto& g=s.g;
  s.warm(105000);
  assert(!g.plan(s.t,32768) && !strcmp(g.decision,"low_reserve"));
  assert(!g.plan(s.t,105000,0,"prefill") && !strcmp(g.decision,"prefill"));
  assert(!g.plan(s.t,105000,5400) && !strcmp(g.decision,"worker_latency"));
  unsigned normal=g.plan(s.t,105000);
  assert(normal && g.slackMs==300);
  g.cancelUnused();
  unsigned slower=g.plan(s.t,105000,350);
  assert(slower<normal && slower>0 && g.slackMs==355);
  assert(105000-(slower+355)*21250/1000>=64774);
  assert(PageReserve::hold(slower-5,slower,g.floor+512,g.floor));
  assert(!PageReserve::hold(slower-4,slower,g.floor+512,g.floor));
  assert(!PageReserve::hold(0,slower,g.floor,g.floor));
  assert(!PageReserve::hold(0,0,105000,g.floor));
  PageWindow page;
  page.begin(s.t,105000,3,1,0);
  for(int code:{0,4})assert(!strcmp(page.releaseReason(s.t+100,3,1,false,false,false,code,false,false),"acl"));
  assert(!strcmp(page.releaseReason(s.t+1,3,1,true,false,false,-1,false,false),"cancel"));
  assert(!strcmp(page.releaseReason(s.t+1,4,1,false,false,false,-1,false,false),"station"));
  assert(!strcmp(page.releaseReason(s.t+1,3,2,false,false,false,-1,false,false),"session"));
  assert(!strcmp(page.releaseReason(s.t+1,3,1,false,true,false,-1,false,false),"wifi"));
  s.release(80000);
  for(unsigned i=1;i<=9;++i)s.tick(80000-i*1500);
  assert(!g.plan(s.t,100000) && !strcmp(g.decision,"delivery_deficit"));
  s.tick(66500);
  assert(!g.plan(s.t,66500) && !strcmp(g.decision,"refill_unstable"));
  g.sample(s.t,1,3,false,0,0);
  assert(!g.sampling && !g.recovering && !g.expired);
  s.warm(100000);
  assert(g.plan(s.t,100000)>0);
  s.release(83000);
  g.sample(s.t+30,2,3,true,100000,0);
  assert(!g.recovering && !g.settled && !g.rate);
}

static void lifecycle(){
  for(bool manual:{false,true}){
    Device d;d.id.bytes[0]=5;
    Policy p;
    p.saved.remember(d);p.power(true);
    if(manual)p.choose(d);
    Stream s;s.warm(102400);
    AclFence f;
    assert(f.wait(0,true,true,false));
    assert(p.poll(1,!f.pending,true,false)==Op::None && p.attempts==0);
    assert(!f.wait(200,false,true,true));
    assert(p.poll(200,true,true,false)==Op::Connect && p.manual==manual);
    assert(s.g.plan(s.t,102400)>0 && p.attempts==1);
    s.release(80000);
    p.gone(5328,4,0);
    assert(p.waiting && p.poll(8327,true,true,false)==Op::None);
    s.plateau(102400,3);
    assert(s.g.settled && p.poll(8328,true,true,false)==Op::Connect);
    assert(s.g.plan(s.t,102400)>0);
    p.linked(8400);
    assert(!p.handoff(true,false) && p.handoff(true,true));
    p.power(false);
    assert(p.poll(8500,true,true,false)==Op::Disconnect);
    p.gone(8600);
    assert(!p.losses && !p.waiting);
  }
  LinkEvidence e;
  e.reason=0x15;
  assert(!strcmp(e.termination(false,false),"peer-power-off"));
  assert(!strcmp(e.termination(true,true),"speaker"));
  e.reason=-1;
  assert(!strcmp(e.termination(false,false),"unexpected"));
  assert(!strcmp(e.termination(true,false),"local-request"));
}
int main(){
  stale();protection();lifecycle();
  LanTrial trial;
  for(const char* v:{"WG044 LAN100","WG045 LAN100","WG044 LAN32","WG045 LAN32","WG045 LAN100x","WG045 LAN3"}){
    for(const char* p=v;*p;++p)assert(!trial.accept(*p));
    assert(trial.accept('\r')==(strlen(v)==12?100:strlen(v)==11?32:0));
    assert(!trial.accept('\n'));
  }
  puts("PASS WG.04.5 first dial, 42195 ms plateau, debt, latency, ACL lifecycle and LAN aliases");
}
