#include "TouchTrace.h"
#include <cassert>
#include <cstdio>

struct Button {
  bool down, click, hold, up;
  bool isPressed() const { return down; }
  bool wasClicked() const { return click; }
  bool wasHold() const { return hold; }
  bool wasReleased() const { return up; }
};

struct Points {
  static constexpr unsigned TOUCH_MAX_POINTS = 5;
  struct Raw { int16_t x,y; uint16_t id; };
  struct Detail { bool down; bool isPressed() const { return down; } };
  unsigned count;
  Raw raw[5];
  Detail detail[5];
  unsigned getCount() const { return count; }
  Raw getTouchPointRaw(unsigned i) const { return raw[i]; }
  Detail getDetail(unsigned i) const { return detail[raw[i].id]; }
};
struct Input { Points Touch; Button BtnA, BtnB, BtnC; };

struct Port {
  char line[512] = {};
  int space = 0;
  int availableForWrite() const { return space; }
  size_t write(const uint8_t* data, size_t len) {
    assert(len < sizeof(line));
    memcpy(line,data,len);
    line[len] = 0;
    return len;
  }
};

int main() {
  TouchTrace trace;
  PeriodicReport report;
  char slot[2048];
  report.attach(slot,sizeof(slot));
  Port port;
  unsigned callbacks=0, ticks=0;
  auto send = [&](){
    report.grant();
    report.service(port,[&](){return ++ticks;},[&](){++callbacks;});
    return report.collect();
  };
  Input m{};
  auto& t=m.Touch;
  trace.sample(100,m);
  trace.finishPoll();
  trace.publish(report);
  assert(report.idle());

  // One finger starts on B, briefly adds C, then releases both together.
  t.count=1;
  t.raw[0]={160,262,0};
  t.detail[0].down=true;
  m.BtnB.down=true;
  trace.sample(120,m);
  trace.finishPoll();
  t.raw[0]={216,258,0};
  m.BtnC.down=true;
  trace.sample(140,m);
  trace.finishPoll();
  t.raw[0]={159,264,0};
  trace.sample(175,m);
  trace.finishPoll();
  // M5Unified can still report a slot with an end state. Ignore its coordinates.
  t.detail[0].down=false;
  t.raw[0]={0,0,0};
  m.BtnB=m.BtnC=Button{false,true,false,true};
  trace.sample(195,m);
  trace.action("station+");
  trace.finishPoll();

  // The active periodic snapshot always wins, even with a blocked UART.
  report.printf("stats\n");
  assert(report.publish(200,10,5));
  trace.publish(report);
  assert(!send());
  port.space=127;
  assert(send() && !strcmp(port.line,"stats\n") && callbacks==1);
  trace.publish(report);
  port.space=0;
  assert(!send());
  port.space=127;
  assert(send());
  assert(!strcmp(port.line,"[TOUCH] t=120 ms=75 n=3 dt=20/35 id=0>0 ids=1 peak=1 "
    "xy=160,262>159,264 x=159..216 y=258..264 down=B seen=BC click=BC hold=- up=BC act=station+ drop=0\n"));
  assert(callbacks==1 && report.started==200 && report.startFill==10 &&
         report.formatUs==5 && report.maxSendUs==1);

  // ID reordering, duplicate slot, strip exit, long hold and clock rollover.
  m=Input{};
  t.count=1;
  t.raw[0]={155,261,2};
  t.detail[2].down=true;
  m.BtnB.down=true;
  trace.sample(UINT32_MAX-99,m);
  trace.finishPoll();
  t.count=3;
  t.raw[0]={246,258,1};
  t.raw[1]={154,239,2};
  t.raw[2]={1,1,2};
  t.detail[1].down=true;
  m.BtnB.hold=true;
  trace.sample(400,m);
  trace.action("enterSetup");
  trace.finishPoll();
  m=Input{};
  m.BtnB.up=true;
  m.BtnC.click=true;
  trace.sample(420,m);
  trace.action("menu+");
  trace.finishPoll();
  trace.publish(report);
  assert(send() && strstr(port.line,"ms=520 n=2 dt=20/500 id=2>2 ids=6 peak=2"));
  assert(strstr(port.line,"xy=155,261>154,239 x=154..246 y=239..261"));
  assert(strstr(port.line,"click=C hold=B up=B act=enterSetup,menu+"));

  // A held volume control must not fill the action list with repeats.
  m=Input{};
  t.count=1;
  t.raw[0]={60,257,0};
  t.detail[0].down=true;
  m.BtnA.down=true;
  trace.sample(430,m);
  for (int i=0; i<100; ++i) trace.action("vol-");
  trace.finishPoll();
  m=Input{};
  trace.sample(450,m);
  trace.action("station+");
  trace.finishPoll();
  trace.publish(report);
  assert(send() && strstr(port.line,"act=vol-,station+ drop=0"));

  // Five separate taps with no consumer. Keep four, count one dropped.
  for (unsigned i=0;i<5;++i) {
    m=Input{};
    t.count=1;
    t.raw[0]={60,250,0};
    t.detail[0].down=true;
    m.BtnA.down=true;
    trace.sample(500+i*50,m);
    trace.finishPoll();
    m=Input{};
    trace.sample(520+i*50,m);
    trace.finishPoll();
  }
  for (unsigned i=0;i<4;++i) {
    trace.publish(report);
    assert(send() && strstr(port.line,i ? "drop=0" : "drop=1"));
  }
  trace.publish(report);
  assert(report.idle() && callbacks==1 && !report.errors);
  report.printf("stats again\n");
  assert(report.publish(900,20,8) && send() && callbacks==2);
  std::puts("PASS deferred touch gestures, simultaneous clicks, IDs, wrap and backpressure");
}
