#include "WifiFrame.h"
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
  Frame frame{};
  frame.page=Page::Password;
  frame.password=PasswordField{};
  auto& field=frame.password;
  for(unsigned n=0;n<=64;++n) {
    field.count=uint8_t(n);
    assert(field.caretX()>=5 && field.caretX()+2<=232);
    assert(field.caretY()==(n<=16?39:n<=32?33:45));
    if(n==16 || n==32 || n==64) assert(field.caretX()==229);
    if(n==33) assert(field.caretX()==12);
  }
  k.reset();
  k.format(field,entry,0);
  assert(!field.visible && !field.brief && field.count==0);
  k.type('a',entry,100);
  k.type('b',entry,900);
  k.format(field,entry,1899);
  assert(field.count==2 && !strcmp(field.value,"*b") && field.brief);
  assert(!k.expire(1899) && k.expire(1900) && !k.expire(1901));
  assert(field.expire(1900) && !strcmp(field.value,"**")); // delayed display
  k.format(field,entry,1900);
  assert(!strcmp(field.value,"**") && !field.brief);
  k.type('c',entry,2000);
  k.type(Keyboard::Erase,entry,2010);
  k.format(field,entry,2011);
  assert(!strcmp(entry,"ab") && !strcmp(field.value,"**") && !k.expire(3010));
  assert(Keyboard::hit(0,276,26)==Keyboard::Eye);
  assert(Keyboard::hit(3,319,53)==Keyboard::Eye);
  assert(!Keyboard::hit(0,275,39) && !Keyboard::hit(0,298,25));
  assert(Keyboard::hit(0,298,54)=='p');
  assert(!k.sample(c));
  c.p[0]={0,298,39};
  c.count=1;
  assert(!k.sample(c));
  c.count=0;
  const int eye=k.sample(c);
  assert(eye==Keyboard::Eye);
  k.type('d',entry,3100);
  k.type(eye,entry,3110);
  k.type(Keyboard::Space,entry,3120);
  k.format(field,entry,5000);
  assert(field.visible && !field.brief && !strcmp(field.value,"abd "));
  k.type(Keyboard::Erase,entry,5010);
  k.type(eye,entry,5020);
  k.format(field,entry,5020);
  assert(!field.visible && !strcmp(field.value,"***"));
  k.type('!',entry,UINT32_MAX-499);
  assert(!k.expire(499) && k.expire(500));
  k.type(eye,entry,501);
  k.reset(); // leave and reopen
  k.format(field,entry,502);
  assert(!field.visible && !field.brief && !strcmp(field.value,"****"));
  while(*entry) k.type(Keyboard::Erase,entry,503);
  k.type(Keyboard::Erase,entry,504);
  k.type(Keyboard::Space,entry,505);
  for(int i=0;i<80;++i) k.type('a'+i%26,entry,600+i);
  assert(strlen(entry)==64 && entry[0]==' ');
  k.format(field,entry,1661);
  assert(field.brief && field.value[63]==entry[63]);
  assert(k.expire(1662)); // rejected input at capacity did not restart timer
  k.type(eye,entry,1664);
  k.format(field,entry,1664);
  assert(field.count==64 && !strcmp(field.value,entry));
  frame.scrub();
  for(char ch:field.value) assert(ch==0);
  k.type(Keyboard::Erase,entry,1665);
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
  std::puts("PASS keyboard, reveal timeout, eye, scrub, strip exclusion, secret input and final release");
}
