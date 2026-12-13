#define AWC_WIFI_TEST
#include "WifiScanAdapter.h"
#include <cassert>
#include <cstdio>
using namespace radioWifi;
int main() {
  Scanner scan;
  for(unsigned i=0;i<100;++i) {
    assert(scan.begin(0));
    scan.poll(0,i,false,false);
    assert(!scan.begin(1));
    scan.poll(20,i+1,false,false);
    assert(!scan.running && !scan.lease.blocked() && !fake::allocations);
  }
  // Missing DONE. No marker acknowledgement, even at timeout.
  assert(scan.begin(0));
  scan.poll(0,100,false,false);
  scan.poll(8000,100,false,false);
  scan.poll(9500,100,false,false);
  assert(!scan.running && !scan.begin(9600) && !fake::allocations);
  assert(!fake::clears && fake::stops==1);
  scan.retry(9700);
  scan.poll(9700,100,false,false);
  fake::ack=fake::marker;
  fake::failClear=true;
  scan.poll(9800,100,false,false);
  scan.poll(11300,100,false,false);
  assert(scan.lease.blocked() && !scan.begin(11400));
  fake::failClear=false;
  scan.retry(11500);
  scan.poll(11500,100,false,false);
  assert(!scan.lease.blocked() && !scan.running);
  // Failed stop. No rearm until DONE or successful stop + queue barrier.
  assert(scan.begin(0));
  scan.poll(0,100,false,false);
  fake::failStop=true;
  scan.poll(20,100,false,true);
  scan.poll(1520,100,false,true);
  assert(scan.lease.blocked() && !scan.begin(1600));
  scan.retry(1700);
  scan.poll(1700,101,false,false);
  assert(!scan.running && !scan.lease.blocked());
  fake::failStop=false;
  assert(scan.begin(0));
  scan.poll(0,101,false,false);
  fake::freeBytes=16000;
  scan.poll(20,101,false,false);
  assert(scan.running && scan.lease.stopping);
  scan.poll(120,102,false,false);
  assert(!scan.running && !fake::allocations);
  fake::freeBytes=40000;
  assert(scan.begin(0));
  scan.poll(0,102,false,false);
  fake::failGet=true;
  scan.poll(20,103,false,false);
  assert(!scan.running && scan.error && !scan.lease.blocked() && !fake::allocations);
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
