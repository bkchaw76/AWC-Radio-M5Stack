#include "BtOutputPolicy.h"
#include <cassert>
#include <cstdio>
using P=BtOutputPolicy;

int main() {
  P cold;
  cold.select(false);
  assert(cold.handle(P::Boot,true)==P::Ignore && !cold.attempt());
  cold.select(true);
  assert(cold.handle(P::Wake,true)==P::ConnectSaved);
  assert(cold.attempt() && cold.attempts.load()==1);
  assert(cold.handle(P::Up,true)==P::Pass);
  assert(cold.handle(P::Down,true)==P::Pass); // genuine outage still reaches recovery
  assert(cold.handle(P::Beat,true)==P::Pass && cold.attempt());
  cold.select(false);
  assert(!cold.live() && !cold.attempt());
  assert(cold.handle(P::Wake,true)==P::DropLink);
  assert(cold.handle(P::Up,true)==P::DropLink); // late connection
  assert(cold.handle(P::Down,true)==P::Ignore);
  for(int n=0;n<12;++n) assert(cold.handle(P::Beat,true)==P::Ignore && !cold.attempt());
  assert(cold.attempts.load()==2);
  for(int n=0;n<30;++n) {
    cold.select(true);
    assert(cold.needsWake() && cold.handle(P::Wake,true)==P::ConnectSaved);
    assert(cold.attempt() && cold.handle(P::Up,true)==P::Pass);
    cold.select(false);
    cold.select(true); // consume off/on as one wake, still retire old link
    assert(!cold.live() && cold.handle(P::Wake,true)==P::DropLink);
    assert(!cold.attempt() && cold.handle(P::Up,true)==P::DropLink);
    assert(cold.handle(P::Down,true)==P::ConnectSaved);
    assert(cold.attempt());
    cold.select(false);
    assert(cold.handle(P::Wake,true)==P::DropLink);
    assert(cold.handle(P::Beat,true)==P::DropLink);
    assert(cold.handle(P::Beat,true)==P::Ignore); // no terminal event for failed page
  }
  P gap;
  assert(gap.handle(P::Boot,false)==P::Discover);
  gap.found=true;
  gap.select(false);
  assert(gap.handle(P::Wake,false)==P::CancelScan);
  gap.select(true);
  gap.stopped=true;
  assert(gap.handle(P::Wake,false)==P::Discover); // discard stale candidate
  gap.found=true;
  gap.stopped=true;
  assert(gap.handle(P::Wake,false)==P::Remember);
  assert(gap.attempt());
  gap.select(false);
  assert(gap.handle(P::Down,true)==P::Ignore);
  gap.stopped=true;
  assert(gap.handle(P::Wake,true)==P::Ignore && !gap.needsWake());
  assert(gap.handle(P::Up,true)==P::DropLink);
  assert(gap.handle(P::Down,true)==P::Ignore);
  puts("PASS saved peer, discovery, late events, intentional loss and rapid output changes");
}
