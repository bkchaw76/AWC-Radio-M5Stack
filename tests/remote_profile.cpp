#include "RemoteProfile.h"
#include "RemoteTiming.h"
#include "PeriodicReport.h"
#include <cassert>
#include <cstdio>
int main() {
  remote::Profile p{};
  p.beginStep(3,10,9);
  p.socketTime(true,42);
  p.finishStep(3,72,11,9,true,false);
  p.beginStep(3,11,9);
  p.socketTime(false,3);
  p.finishStep(4,21828001,42011,41009,false,false);
  p.socketTime(false,999); // outside handshake
  p.beginStep(15,42011,41009);
  p.finishStep(16,43,42011,42011,false,true);
  assert(p.slowFrom==3 && p.slowTo==4 && p.slowUs==21828001);
  const auto& r=p.rows[3];
  assert(r.us==21828073 && r.longest==21828001 && r.calls==2);
  assert(r.rxUs==42 && r.txUs==3 && r.alloc==42001 && r.freed==41000);
  assert(r.reads==1 && !r.writes && p.rows[15].writes==1);
  p.beginStep(300,UINT32_MAX,1);
  p.finishStep(300,1,0,1,false,false);
  assert(p.rows[remote::Profile::unknown].alloc==1);
  p.allocation(64,true,7);
  p.allocation(65,false,0);
  p.allocation(256,false,0);
  p.allocation(257,false,0);
  p.allocation(16384,true,55);
  assert(p.sizes[0]==1 && p.sizes[1]==2 && p.sizes[2]==1 && p.sizes[3]==1);
  assert(p.sampleA==1 && p.allocUs==7 && p.largeUs==55);
  char storage[4608]={};
  PeriodicReport out;
  out.attach(storage,sizeof(storage));
  remote::Summary s;
  s.print(out);
  for(auto& row:p.rows) memset(&row,0xff,sizeof(row));
  p.print(out);
  assert(out.publishEvent() && strstr(storage,"from=3 to=4") && strstr(storage,"id=18 "));
  p.reset();
  assert(!p.slowUs && !p.rows[3].calls && !p.sampleA && !p.requested);
  puts("PASS TLS state attribution, BIO, allocator deltas, reset and deferred report bounds");
}
