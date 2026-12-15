#include <cassert>
#include <cstdio>
#include "BtDevices.h"
#include "PageWindow.h"
using namespace radioBt;

int main(){
  PageWindow w;
  assert(!w.wait(0,true,false,0));
  assert(!w.wait(1,true,true,163840));
  assert(w.wait(2,true,true,33000));
  assert(!w.wait(502,true,true,34000));
  assert(w.wait(700,true,true,33000));
  assert(w.wait(2100,true,true,72000));
  assert(!w.wait(2200,true,true,75000));
  assert(!PageWindow::safe(24576) && !PageWindow::safe(~0u));
  assert(PageWindow::safe(32768) && PageWindow::safe(102400));
  w.sample(1000,100);w.sample(2000,17100);
  assert(w.baseRate==17000);
  for(unsigned i=0;i<1000;++i){
    const unsigned t=0xffffff00u+i;
    w.begin(t,102400,7,8,0xfffffffeu);
    assert(!w.update(t+200,99000,7,8,500,true));
    assert(w.active && w.lowest==99000 && w.bytes==502);
    assert(w.update(t+5130,24576,7,8,900,false));
    assert(!w.active && w.elapsed==5130);
    assert(!w.update(t+5131,24576,7,8,900,false));
    w.begin(t,33792,1,2,42);
    assert(w.update(t+20,33792,2,2,43,true)); // station
    w.begin(t,33792,1,2,42);
    assert(w.update(t+20,33792,1,3,43,true)); // new session
    w.begin(t,33792,1,2,42);
    assert(w.update(t+5300,33792,1,2,43,true)); // lost callback
  }
  Policy p;
  Device d;d.id.bytes[0]=1;
  p.power(true);p.choose(d);
  assert(p.poll(0,true,true,false)==Op::Connect);
  w.begin(0,64000,1,1,0);
  assert(w.update(300,61000,1,1,250,false)); // successful ACL
  p.linked(900);
  assert(!p.handoff(true,false) && p.handoff(true,true));
  p.gone(1000);
  assert(p.losses==1 && p.poll(3999,true,true,false)==Op::None);
  assert(p.poll(4000,true,true,false)==Op::Connect);
  w.begin(4000,48000,1,1,9000);
  p.disconnect();
  assert(p.poll(4100,true,true,false)==Op::Disconnect);
  assert(w.update(4100,45000,1,1,10000,p.desired()));
  assert(p.poll(5000,true,true,false)==Op::None);
  p.gone(5100,4);
  assert(!p.waiting && !p.target.id.valid());
  puts("PASS bounded paging, refill floor, station/session fences, cancellation and automatic recovery");
}
