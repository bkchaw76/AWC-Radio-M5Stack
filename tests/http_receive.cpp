#include "HttpReceiveHealth.h"
#include "PeriodicReport.h"
#include <cassert>
#include <cstdio>
#include <cstring>

using namespace httpRx;
int main(){
  Meter m;
  m.enter(Meter::Receiving,UINT32_MAX-49);
  m.poll(50,5096,1024);
  m.poll(85,0,0);
  m.poll(90,2,0); // framing only, not an empty socket or AAC
  m.woke(5,12);m.woke(5,4);
  m.enter(Meter::Full,120);
  auto a=m.take(4120);
  assert(a.full==4000 && a.gap==100 && a.backlog==5096 && a.wake==7);
  assert(a.polls==3 && a.empty==1 && a.rx==1024);
  m.enter(Meter::Boundary,4124);
  m.enter(Meter::Receiving,6124);
  m.poll(6129,4096,384);
  auto b=m.take(6133);
  assert(b.gap==5 && b.fence==2000 && b.full==4 && b.rx==384);
  m.enter(Meter::Off,6134);
  assert(m.take(10000).gap==5);
  assert(!m.take(20000).gap);
  a.add(b);
  assert(a.rx==1408 && a.polls==4 && a.full==4004 && a.fence==2000);
  assert(rate(9000,1500)==6000 && !rate(1,0));

  Monitor monitor;
  Context c{Mode::Play,1,3,1};
  monitor.observe(c);monitor.finish(0,80000,Counts{});
  Counts input;
  input.rx=6000;
  for(unsigned i=1;i<=4;++i){
    monitor.consumed+=6000;
    monitor.finish(i*1000,80000,input);
  }
  assert(monitor.interval.span==4000 && monitor.interval.used==24000);
  assert(monitor.latest.reserveMs==13333 && monitor.latest.key.session==1);
  c.session=2;monitor.observe(c);
  monitor.finish(5000,1000,input);
  assert(monitor.latest.mixed && !monitor.latest.reserveMs);
  Trace tr;
  tr.begin(monitor.latest,UINT32_MAX-9);
  tr.phase(monitor.latest,20,"handshake",true);
  tr.complete(monitor.latest,50);
  tr.follow(monitor.latest,5049);assert(tr.size==3);
  tr.follow(monitor.latest,5050);assert(tr.events[3].mark==Trace::Post5);
  tr.begin(monitor.latest,8000);
  tr.follow(monitor.latest,10050);
  assert(tr.events[5].id==1 && tr.events[5].mark==Trace::Post10);
  assert(!strcmp(tr.events[5].stage,"overlap"));
  tr.follow(monitor.latest,30050);
  assert(tr.events[6].mark==Trace::Post30 && tr.events[1].dt==30);
  char data[1024]={};
  PeriodicReport report;
  report.attach(data,sizeof(data));
  assert(tr.print(report) && report.publishEvent() && strstr(data,"[HTTP FLOW] before"));
  for(unsigned i=0;i<50;++i)tr.phase(monitor.latest,31000+i,"tcp",true);
  assert(tr.size==24 && tr.dropped);
  Events queue;
  for(unsigned i=0;i<34;++i)queue.post(Events::Recovery,0,5001,0,i,9);
  assert(queue.lost.load()==2);
  PeriodicReport log;
  log.attach(data,sizeof(data));
  assert(queue.print(log) && log.publishEvent() && strstr(data,"sid=3 "));
  puts("PASS HTTP polls, holds, gaps, session isolation, UART bounds and TLS correlation");
}
