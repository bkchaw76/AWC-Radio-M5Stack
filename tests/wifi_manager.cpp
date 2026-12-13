#define AWC_WIFI_TEST
#include "../src/WifiManager.cpp"
#include <cassert>
#include <cstdio>
using namespace radioWifi;

int main() {
  Profiles p{};
  p.init();
  assert(p.next(0)==-1);
  for(int failure=0;failure<Bootstrap::Done;++failure) {
    Bootstrap b;
    unsigned calls[Bootstrap::Done]={};
    auto step=[&](Bootstrap::Stage stage){
      ++calls[stage];
      assert(!b.run([](Bootstrap::Stage){return true;}));
      return int(stage)!=failure || calls[stage]>1;
    };
    assert(!b.run(step) && b.state==Startup::Failed);
    assert(b.run(step) && b.run(step) && b.state==Startup::Ready);
    for(int i=0;i<Bootstrap::Done;++i) assert(calls[i]==(i==failure?2u:1u));
  }
  std::atomic<unsigned> hold{7},http{6},display{7};
  std::atomic<bool> boundary{false};
  assert(!workersReady(hold,http,display,boundary));
  http=7;display=6;
  assert(!workersReady(hold,http,display,boundary));
  display=7;boundary=true;
  assert(!workersReady(hold,http,display,boundary));
  boundary=false;
  assert(workersReady(hold,http,display,boundary));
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
  RecoveryTimer timer;
  uint32_t down=10;
  assert(!timer.due(true,false,true,70010,down,60000));
  assert(!timer.due(false,false,true,90000,down,60000) && down==90000);
  assert(!timer.due(false,false,true,149999,down,60000));
  assert(timer.due(false,false,true,150000,down,60000));
  assert(!timer.due(false,true,true,150001,down,60000) && !down);

  // Run Manager itself, with the radio, clock, event queue and NVS substituted.
  Manager m;
  auto tick=[&](unsigned delta,bool playing=false){fake::now+=delta;m.tick(playing);};
  auto back=[&](){m.input(false,false,false,true);};
  auto select=[&](){m.input(false,false,true,false);};
  auto enter=[&](){m.enter();tick(1,true);assert(m.intentional());};
  m.begin();
  tick(200);
  assert(!fake::joins);
  fake::emit(ARDUINO_EVENT_WIFI_STA_DISCONNECTED);
  fake::ack=fake::marker;
  tick(1);tick(1);
  assert(!fake::joins); // late first-failure disconnect required a new marker
  fake::ack=fake::marker;
  tick(1);
  assert(fake::joins==1);
  fake::emit(ARDUINO_EVENT_WIFI_STA_GOT_IP);
  tick(1);
  assert(!m.initialized());
  fake::emit(ARDUINO_EVENT_WIFI_STA_CONNECTED);
  fake::ip=true;
  fake::emit(ARDUINO_EVENT_WIFI_STA_GOT_IP);
  tick(1);
  fake::probeResult=1;
  tick(1);
  assert(m.initialized() && !m.visible() && fake::bootCalls==1);

  enter();select();back(); // cancel while waiting for both workers
  tick(8000);
  assert(m.idle() && fake::held && m.intentional());
  back();back();
  assert(m.visible() && fake::held);
  fake::workers=true;
  select();tick(1); // retry -> server verification
  back();tick(1); // cancel probe
  assert(m.idle() && fake::held && m.intentional());
  back();back();
  assert(!m.visible() && !fake::held && !fake::play && !m.intentional());
  tick(3000);tick(1);tick(1);
  assert(fake::play && !fake::held && !m.visible() && fake::bootCalls==1);

  enter();select();tick(1);tick(1);
  assert(fake::held && fake::starts==1);
  back();tick(20);
  fake::ack=fake::marker;
  tick(100);
  fake::ip=false;
  fake::emit(ARDUINO_EVENT_WIFI_STA_DISCONNECTED);
  tick(1);back();back();
  assert(!fake::held && !fake::play && !m.visible());
  tick(10000);tick(1);tick(200);
  fake::ack=fake::marker;
  tick(1);
  assert(fake::held && fake::joins==2);
  fake::emit(ARDUINO_EVENT_WIFI_STA_CONNECTED);
  fake::ip=true;
  fake::emit(ARDUINO_EVENT_WIFI_STA_GOT_IP);
  tick(1);tick(1);
  assert(fake::play && !fake::held && fake::bootCalls==1);
  std::puts("PASS production manager, recovery, queue barriers and resumable bootstrap");
}
