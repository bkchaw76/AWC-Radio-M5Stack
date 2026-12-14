#include "HttpReceiveHealth.h"
#include <cassert>
#include <cstdio>
using namespace httpRx;
int main() {
  constexpr unsigned cap=262144;
  History h;
  uint32_t now=UINT32_MAX-2000;
  Context c{Mode::Play,10,55,1};
  auto ok=[&](unsigned fill){return h.allows(c,now,fill,cap);};
  auto add=[&](unsigned rx,unsigned use,unsigned full=0,unsigned fence=0){
    Counts n;
    n.rx=rx;n.full=full;n.fence=fence;
    now+=1000;
    h.sample(c,true,now,1000,n,use);
  };
  assert(!ok(cap));
  for(int i=0;i<3;++i)add(6140,6140);
  assert(!ok(cap));
  add(6140,6140);
  assert(!ok(55*1024) && !ok(61399) && ok(61400) && h.reserve(61400)==10000);
  assert(!ok(cap+1) && !h.allows(c,now+1501,cap,cap));
  ++c.station;
  assert(!ok(cap));
  for(int i=0;i<4;++i)add(16900,16900);
  assert(!ok(168999) && ok(169000));
  ++c.output;
  assert(!ok(cap));
  for(int i=0;i<4;++i)add(6140,6140);
  ++c.session;
  assert(!ok(cap));
  for(int i=0;i<4;++i)add(1000,6140);
  assert(h.deficit==4000 && !ok(cap));
  for(int i=0;i<4;++i)add(5900,6140);
  assert(h.deficit==8000 && !ok(cap));
  add(1024,6140,900);
  assert(!h.deficit && ok(cap)); // intentional backpressure
  add(0,0,0,500);
  assert(!ok(cap));
  for(int i=0;i<4;++i)add(i%2?8192:4096,6144);
  assert(!h.deficit && ok(61440));
  add(6144,6145);
  assert(!ok(61440)); // 6144.25 B/s, never round demand down
  add(0,0);
  assert(!ok(cap));
  c.mode=classify(false,false,false,true,false,false);
  assert(c.mode==Mode::MediaWait && !ok(cap));
  c.mode=classify(false,false,true,false,false,false);
  assert(c.mode==Mode::Fence && !ok(cap));
  c.mode=classify(false,true,false,false,false,false);
  assert(c.mode==Mode::Switching && !ok(cap));
  c.mode=classify(false,false,false,false,true,false);
  assert(c.mode==Mode::Recovery && !ok(cap));
  c.mode=classify(false,false,false,false,false,true);
  assert(c.mode==Mode::Prefill && !ok(cap));
  c.mode=classify(true,false,false,true,true,false);
  assert(c.mode==Mode::Stopped && ok(0));
  puts("PASS HTTP reserve, rate precision, stale history, media wait, recovery and stopped playback");
}
