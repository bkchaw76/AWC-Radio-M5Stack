// Use the real button state machine from PlatformIO's pinned M5Unified.
#define M5UNIFIED_IMPLEMENTATION
#include <utility/Button_Class.inl>
#include "Core2Buttons.h"
#include "TouchTrace.h"
#include <cassert>
#include <cstdio>
#include <cstring>
#include <initializer_list>

struct Contacts {
  static constexpr unsigned TOUCH_MAX_POINTS = 5;
  struct Point { int x, y; unsigned id; bool live; };
  struct Detail { bool live; bool isPressed() const { return live; } };
  Point points[5] = {};
  unsigned count = 0;
  unsigned getCount() const { return count; }
  const Point& getTouchPointRaw(unsigned i) const { return points[i]; }
  Detail getDetail(unsigned i) const { return {points[i].live}; }
};

struct Fixture {
  Contacts touch;
  Core2Buttons<Contacts> keys{touch};
  void poll(uint32_t time, std::initializer_list<Contacts::Point> points) {
    touch.count = 0;
    for (auto p : points) touch.points[touch.count++] = p;
    keys.update(time,time);
  }
  unsigned down() const {
    return keys.BtnA.isPressed() | (keys.BtnB.isPressed()<<1) | (keys.BtnC.isPressed()<<2);
  }
  unsigned clicks() const {
    return keys.BtnA.wasClicked() | (keys.BtnB.wasClicked()<<1) | (keys.BtnC.wasClicked()<<2);
  }
};

int main() {
  Fixture f;
  uint32_t t=100;
  // All X values, including 94/95, 239/240 and the measured ranges.
  for (int x=-1; x<=320; ++x) {
    const unsigned expected = x<0 || x>319 ? 0 : x<=94 ? 1 : x<=239 ? 2 : 4;
    f.poll(t,{{x,240,0,true}});
    assert(f.down()==expected && !f.clicks());
    f.poll(t+20,{{x,279,0,false}}); // cached release entry
    assert(!f.down() && f.clicks()==expected);
    f.poll(t+40,{});
    assert(!f.clicks());
    t+=60;
  }

  for (int x : {162,186,216,222,239}) {
    f.poll(t,{{x,261,1,true}});
    assert(f.down()==2 && f.keys.BtnB.wasPressed());
    f.poll(t+480,{{305,260,1,true}});
    assert(f.down()==2 && !f.keys.BtnB.wasHold() && !f.keys.volumeStep(t+480));
    f.poll(t+500,{{308,260,1,true}});
    assert(f.keys.BtnB.wasHold() && !f.keys.volumeStep(t+500));
    f.poll(t+700,{{10,260,1,true}});
    assert(f.down()==2 && !f.keys.BtnB.wasHold() && !f.keys.volumeStep(t+700));
    f.poll(t+720,{});
    assert(f.keys.BtnB.wasReleasedAfterHold() && !f.clicks());
    t+=800;
  }

  // Reordering and a second finger cannot acquire C, even after B lifts.
  f.poll(t,{{222,260,2,true}});
  f.poll(t+20,{{300,260,1,true},{245,260,2,true}});
  assert(f.down()==2);
  f.poll(t+40,{{300,260,1,true},{245,260,2,false}});
  assert(!f.down() && f.clicks()==2);
  f.poll(t+640,{{300,260,1,true}});
  assert(!f.down() && !f.clicks() && !f.keys.volumeStep(t+640));
  f.poll(t+660,{});
  assert(!f.clicks());
  t+=700;

  // Screen-origin, simultaneous and out-of-range starts stay unassigned.
  for (int y : {239,280}) {
    f.poll(t,{{216,y,0,true}});
    f.poll(t+20,{{216,260,0,true}});
    assert(!f.down());
    f.poll(t+40,{});
    assert(!f.clicks());
    t+=60;
  }
  f.poll(t,{{10,260,1,true},{300,260,0,true}});
  assert(!f.down());
  f.poll(t+20,{{10,260,1,true}});
  assert(!f.down());
  f.poll(t+40,{});
  assert(!f.clicks());
  f.poll(t+60,{{216,260,0,true},{300,260,0,true}}); // duplicate ID
  assert(f.down()==2);
  f.poll(t+80,{{216,239,0,true}});
  assert(f.clicks()==2 && !f.down());
  f.poll(t+100,{{302,260,0,true}});
  assert(!f.down());
  f.poll(t+120,{});
  assert(!f.clicks());

  // Both volume directions, including wrap and movement across the strip.
  for (int x : {10,22,298,308}) {
    Fixture v;
    const uint32_t start=UINT32_MAX-250;
    const int want=x<95 ? 1 : 3;
    v.poll(start,{{x,279,0,true}});
    assert(!v.keys.volumeStep(start));
    for (unsigned dt : {480u,500u,680u,700u,900u}) {
      v.poll(start+dt,{{170,265,0,true}});
      assert(v.keys.volumeStep(start+dt)==((dt==480 || dt==680)?0:want));
    }
    v.poll(start+920,{});
    assert(!v.clicks() && !v.keys.volumeStep(start+920));
  }

  // The deferred .53 summary retains raw drift and reports only mapped B.
  Fixture b;
  TouchTrace trace;
  PeriodicReport report;
  char slot[2048];
  report.attach(slot,sizeof(slot));
  b.poll(100,{{216,260,0,true}});
  trace.sample(100,b.keys);
  trace.finishPoll();
  b.poll(120,{{306,262,0,true}});
  trace.sample(120,b.keys);
  trace.finishPoll();
  b.poll(140,{});
  trace.sample(140,b.keys);
  if (b.keys.BtnB.wasClicked()) trace.action("nowPlaying");
  trace.finishPoll();
  trace.publish(report);
  assert(!report.idle() && !report.errors);
  assert(std::strstr(slot,"xy=216,260>306,262"));
  assert(std::strstr(slot,"down=B seen=B click=B hold=- up=B act=nowPlaying"));
  std::puts("PASS calibrated Core2 zones, ownership, holds, volume repeats and deferred trace");
}
