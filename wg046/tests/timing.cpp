#include <cassert>
#include <cstdio>
#include <cstring>
#include <initializer_list>
#include "PageTiming.h"
using namespace radioBt;

static void gateTests(unsigned t){
  using Step=PageGate::Step;
  PageGate g;
  unsigned k=g.begin(t,17000);
  assert(g.inspect(t+39,1260,98092,71149)==Step::Wait);
  assert(g.inspect(t+40,1260,98092,71149)==Step::Live);
  assert(!g.acknowledge(k,t+41,98092));
  assert(g.stop(k,t+41,0) && !g.acknowledge(k,t+42,98092));
  const unsigned id=g.begin(t,17000);
  assert(id && id!=k && !g.stop(k,t+2,0) && !g.acknowledge(k,t+3,98092));
  assert(g.acknowledge(id,t+8,98092) && g.acknowledge(id,t+13,98092));
  assert(g.inspect(t+67,1260,98092,71149)==Step::Wait);
  assert(g.inspect(t+68,1260,98092,71149)==Step::Quiet);
  assert(!g.commit(k,t+68,1260,98092,71149,1));
  assert(!g.commit(id,t+68,1260,71149,71149,1));
  assert(g.commit(id,t+68,1260,96000,71149,1));
  assert(!g.commit(id,t+69,1260,96000,71149,2));
  assert(g.acknowledge(id,t+110,98092));
  assert(g.stop(id,t+900,14500) && !g.stop(id,t+905,16700));
  assert(g.tail==14500 && g.stopped==t+900 && g.attempt==1);
  k=g.begin(t,17000);
  assert(g.acknowledge(k,t+1,98092));
  assert(g.inspect(t+26,100,98092,71149)==Step::Quiet);
  assert(!g.acknowledge(k,t+101,98092));
  assert(!g.commit(k,t+101,1260,98092,71149,2));
  g.stop(k,t+102,0);
  k=g.begin(t,17000);
  assert(g.acknowledge(k,t+2,98092));
  assert(g.stop(k,t+45,0) && !g.commit(k,t+63,1260,98092,71149,2));
}

static void retryTests(unsigned start){
  PageReserve g;
  for(unsigned i=0;i<=2;++i)
    g.sample(start-3000+i*1000,1,3,true,98092+17000*i,17000*i);
  assert(g.plan(start-1000,98092)>1200 && g.floor==71149);
  g.resume(start,132092,56092);
  for(unsigned i=1;i<=7;++i)
    g.sample(start+1000*i,1,3,true,56092+95015+17000*i,56092+17000*i);
  assert(g.recovering && g.stable);
  RetryOpportunity w;
  const unsigned due=start+7249;
  assert(!w.defer(g,start+6799,start+6799,95015,0,nullptr));
  assert(!w.defer(g,due,due,95015,0,"prefill"));
  assert(!w.defer(g,due,due,33000,0,nullptr));
  assert(!w.defer(g,due,due,95015,5400,nullptr));
  auto bad=g;bad.stable=false;
  assert(!w.defer(bad,due,due,95015,0,nullptr));
  bad=g;bad.delivering=false;
  assert(!w.defer(bad,due,due,95015,0,nullptr));
  assert(w.defer(g,due,due,95015,0,nullptr));
  assert(!g.armed && g.recovering && !g.expired);
  assert(w.defer(g,start+7999,due,95015,0,nullptr));
  auto guard=w;
  assert(!guard.defer(g,due+1200,due,95015,0,nullptr));
  g.sample(start+8000,1,3,true,56092+95015+136000,56092+136000);
  assert(!w.defer(g,start+8000,due,95015,0,nullptr) && w.waited==751);
  assert(g.plan(start+8000,95015) && !strcmp(g.decision,"stable_partial"));
  w.reset();assert(!w.pending && !w.waited);
}

static void deliveryTests(unsigned t){
  PageGate g;
  DeliveryWatch w;
  unsigned k=g.begin(t-200,17000);
  assert(g.acknowledge(k,t-180,98000));
  assert(g.commit(k,t-120,1260,95000,71149,31));
  w.hold(k,1);
  assert(g.stop(k,t,20000));
  w.resume(g,t+5,9,1,true);
  assert(w.measuring && w.sample.low==78000 && w.sample.delay==5);
  w.observe(t+20,9,1,77000,1000,1600);
  w.observe(t+249,9,1,76000,2000,2048);
  w.observe(t+250,9,1,77000,3000,4096);
  w.observe(t+499,9,1,77000,3000,3072);
  w.observe(t+500,9,1,77000,4000,4096);
  w.observe(t+999,9,1,77000,5000,5200);
  w.observe(t+1000,9,1,77000,100,200);
  w.observe(t+1500,9,1,76000,0,0);
  w.observe(t+2000,9,1,72000,1000,8000);
  const auto& d=w.posted;
  assert(w.ready.load() && !w.measuring && d.first==20 && d.peakIdle==1000);
  assert(d.n==31 && d.session==9 && d.tunnel && d.low==76000 && d.backlog==5200);
  assert(d.rx250==3000 && d.rx500==9000 && d.rx1000==18000 && d.recovery==1000);
  w.hold(k,1);w.resume(g,t+100,9,1,false);
  w.observe(t+2000,9,1,60000,0,0);
  assert(d.first==20); // unread report retained
  w.ready=false;
  w.hold(k,1);w.resume(g,t+100,9,1,false);
  w.observe(t+2050,9,1,60000,5000,0);
  assert(w.ready && d.first==-1 && d.peakIdle==2000 && d.recovery==-1 && !d.tunnel);
  w.ready=false;
  w.hold(k,1);w.resume(g,t+50,9,2,true);assert(!w.measuring);
  w.hold(k,1);w.resume(g,t+50,9,1,true);
  w.observe(t+2000,10,1,70000,1000,1000);
  assert(!w.ready && !w.measuring);
  w.hold(k,1);w.resume(g,t+50,9,1,true);
  w.observe(t+500,9,2,70000,1000,1000);
  assert(!w.ready && !w.measuring);
}

int main(){
  for(unsigned t:{0u,511831u,0xffffff00u,0xfffff100u}){
    gateTests(t);retryTests(t);deliveryTests(t);
  }
  PageCounts c;
  c.dial(100,false);assert(!c.completed(0));
  assert(c.finish(false,false) && c.completed(0)==1);
  c.dial(8300,true);assert(c.index==2 && c.began==100);
  assert(c.finish(true,false) && !c.finish(false,true));
  assert(c.completed(1)==1 && c.started[1]==1);
  c.dial(13000,true);assert(c.began==13000 && c.index==1);
  assert(c.finish(false,true) && c.completed(1)==1 && c.cancelled[0]==1 && c.completed(0)==1);
  LanTrial trial;
  for(const char* v:{"WG046 LAN100","WG046 LAN32"}){
    for(const char* p=v;*p;++p)assert(!trial.accept(*p));
    assert(trial.accept('\n')==(strlen(v)==12?100:32));
  }
  puts("PASS WG.04.6 worker acknowledgement, cancellation, bounded retry, rollover, delivery and outcomes");
}
