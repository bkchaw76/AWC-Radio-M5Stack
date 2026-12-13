#include "WifiKeyboard.h"
#include "TouchTrace.h"
#include <cassert>
#include <cstdio>
using namespace radioWifi;
struct Cache {
  enum { TOUCH_MAX_POINTS=5 };
  struct Point {
    uint8_t id;
    int16_t x,y;
    bool isPressed() const {return true;}
  };
  Point p[2]={{0,16,65},{1,45,65}};
  unsigned count=0;
  unsigned getCount() const {return count;}
  Point getDetail(unsigned i) const {return p[i];}
  Point getTouchPointRaw(unsigned i) const {return p[i];}
};
struct Input {
  Cache Touch;
  struct Button {
    bool wasReleased() const {return false;}
    bool wasClicked() const {return false;}
    bool wasHold() const {return false;}
    bool isPressed() const {return false;}
  } BtnA,BtnB,BtnC;
};
int main() {
  Keyboard k;
  Cache c;
  c.count=1; assert(!k.sample(c)); // held on entry
  c.count=0; assert(!k.sample(c));
  c.count=1; assert(!k.sample(c));
  c.count=0; assert(k.sample(c)=='q');
  c.count=1; assert(!k.sample(c));
  c.p[0].y=260; assert(!k.sample(c));
  c.p[0].y=65; assert(!k.sample(c));
  c.count=0; assert(!k.sample(c));
  c.count=2; assert(!k.sample(c));
  c.count=1; assert(!k.sample(c));
  c.count=0; assert(!k.sample(c));
  assert(!Keyboard::hit(0,216,240) && !Keyboard::hit(0,222,260));
  assert(Keyboard::hit(0,80,212)==Keyboard::Cancel);
  assert(Keyboard::hit(0,220,212)==Keyboard::Join);
  bool available[128]={};
  for(unsigned page=0;page<4;++page)
    for(int y=65;y<162;y+=36) for(int x=16;x<320;x+=32)
      available[unsigned(Keyboard::hit(page,x,y))]=true;
  for(int ch=33;ch<127;++ch) assert(available[ch]);
  char entry[65]={};
  k.type(Keyboard::Space,entry);
  for(int i=0;i<80;++i) k.type('a'+i%26,entry);
  assert(strlen(entry)==64 && entry[0]==' ');
  k.type(Keyboard::Erase,entry);
  assert(strlen(entry)==63);
  Privacy privacy;
  assert(!privacy.suppress(false,true));
  assert(privacy.suppress(true,false) && privacy.suppress(true,true));
  assert(privacy.suppress(false,true) && privacy.suppress(false,false));
  assert(!privacy.suppress(false,true));
  Input input{};
  TouchTrace trace;
  PeriodicReport report;
  char storage[2048];
  report.attach(storage,sizeof(storage));
  unsigned now=0;
  auto poll=[&](bool visible,unsigned contacts) {
    input.Touch.count=contacts;
    if(!privacy.protect(visible,contacts!=0,trace)) trace.sample(++now,input);
    trace.finishPoll();
  };
  poll(false,1); // in-flight touch when manager opens
  poll(true,1);
  poll(true,0);
  poll(true,1); // password key
  poll(false,1);
  poll(false,0);
  trace.publish(report);
  assert(report.idle());
  poll(false,1);
  poll(false,0);
  trace.publish(report);
  assert(!report.idle());
  std::puts("PASS keyboard, strip exclusion, secret input and final release");
}
