#include "WifiPolicy.h"
#include <cassert>
#include <cstdio>
using namespace radioWifi;

int main() {
  Profiles p{};
  p.init();
  assert(p.next(0)==-1);
  Gate gate;
  assert(!gate.claim(false,false) && !gate.claim(true,false));
  assert(gate.claim(true,true) && !gate.claim(true,true));
  assert(!workersReady(0,0,0,false));
  assert(!workersReady(7,6,7,false) && !workersReady(7,7,6,false));
  assert(!workersReady(7,7,7,true) && workersReady(7,7,7,false));
  for(unsigned flags=0; flags<16; ++flags)
    assert(canResume(flags&1,flags&2,flags&4,flags&8)==(flags==7));
  Attempt a;
  a.begin(UINT32_MAX-100,7);
  assert(!a.expired(19898) && a.expired(19899));
  assert(!a.accept(0,true,true));
  assert(!a.accept(7,true,true));   // stale GOT_IP
  assert(!a.accept(8,true,false));  // previous SSID after cancellation
  assert(!a.accept(8,false,true));  // authentication without DHCP
  assert(a.accept(8,true,true));
  a.begin(30000,8);                // restoration is a new attempt
  assert(!a.accept(8,true,true) && a.accept(9,true,true));
  uint32_t down=10;
  assert(!permitRecovery(true,false,true,70010,down,60000));
  assert(!permitRecovery(false,false,true,70011,down,60000));
  assert(!permitRecovery(false,false,true,130009,down,60000));
  assert(permitRecovery(false,false,true,130010,down,60000));
  assert(!permitRecovery(false,true,true,130011,down,60000) && !down);
  assert(!permitRecovery(false,false,false,140011,down,60000));
  std::puts("PASS offline boot, workers, session and recovery gates");
}
