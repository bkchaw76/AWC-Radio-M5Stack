#include "WifiPolicy.h"
#include <cassert>
#include <cstdio>
using namespace radioWifi;
int main() {
  ScanLease scan;
  for(unsigned i=0;i<100;++i) {
    assert(scan.start(i));
    assert(!scan.start(i) && !scan.take(i));
    assert(scan.take(i+1) && !scan.take(i+1));
  }
  assert(scan.start(100) && scan.stop(1) && !scan.stop(2));
  assert(!scan.lost(1000) && scan.lost(1001));
  scan.retire();
  scan.late(100);
  assert(!scan.start(100));
  scan.late(101);
  assert(!scan.take(101) && scan.start(101) && !scan.take(101));
  assert(scan.stop(2000) && scan.take(102) && !scan.take(102));
  assert(!scanMemory(24575,16000,true) && !scanMemory(40000,12287,true));
  assert(scanMemory(24576,12288,true) && scanMemory(16384,8192,false));
  assert(!scanMemory(16383,16000,false) && !scanMemory(32768,8191,false));
  Results r{};
  Result item{};
  item.ssid[0]='X';
  item.rssi=-65;
  r.add(item);
  item.rssi=-72;
  r.add(item);
  assert(r.count==1 && r.items[0].rssi==-65);
  item.rssi=-56;
  r.add(item);
  item.auth=3;
  item.security=Security::Personal;
  r.add(item);
  assert(r.count==2 && r.items[0].rssi==-56);
  for(int i=0;i<80;++i) {
    snprintf(item.ssid,sizeof(item.ssid),"T%d",i);
    item.rssi=int8_t(-100+i);
    r.add(item);
  }
  assert(r.count==24 && r.items[0].rssi==-21 && r.items[23].rssi==-44);
  std::puts("PASS bounded results, duplicate security, pressure, late scan and stop");
}
