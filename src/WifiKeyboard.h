#pragma once
#include <stdint.h>
#include <string.h>

namespace radioWifi {
struct Keyboard {
  enum { Shift=1, Erase, Symbols, Space, Cancel, Join };
  unsigned page=0;
  int contact=-1, pending=0;
  bool occupied=true;
  static char key(unsigned page,unsigned row,unsigned col) {
    static const char* const layout[4][3]={
      {"qwertyuiop","asdfghjkl-","zxcvbnm.,/"},
      {"QWERTYUIOP","ASDFGHJKL_","ZXCVBNM:;?"},
      {"1234567890","!@#$%^&*()","-_=+[]{}|~"},
      {"1234567890","\\\"'<>:;?/\x60","!@#$%^&*()"}
    };
    return layout[page][row][col];
  }
  static int hit(unsigned page,int x,int y) {
    if(x<0 || x>=320 || y<54 || y>=232) return 0;
    if(y<162) return key(page,(y-54)/36,x/32);
    if(y<198) return x<80?Shift:x<160?Symbols:x<240?Space:Erase;
    return x<160?Cancel:Join;
  }
  void type(int code,char* keyText) {
    size_t n=strlen(keyText);
    if(code==Symbols) page=page>=2?0:2;
    else if(code==Shift) page^=1;
    else if(code==Erase) {if(n) keyText[n-1]=0;}
    else if((code>=32 || code==Space) && n<64) {
      keyText[n]=code==Space?' ':char(code);
      keyText[n+1]=0;
    }
  }
  // Require an empty snapshot on entry and one unambiguous key through lift.
  template<class Cache> int sample(const Cache& cache) {
    unsigned ids=0,count=0;
    int id=-1,code=0;
    for(unsigned i=0;i<cache.getCount();++i) {
      const auto& p=cache.getTouchPointRaw(i);
      if(p.id>=cache.TOUCH_MAX_POINTS || (ids&(1u<<p.id))) continue;
      const auto& d=cache.getDetail(i);
      if(!d.isPressed()) continue;
      ids|=1u<<p.id;
      ++count;
      id=p.id;
      code=p.y<240?hit(page,d.x,d.y):0;
    }
    if(!count) {
      const int result=pending;
      pending=0;occupied=false;contact=-1;
      return result;
    }
    if(!occupied && count==1) {contact=id;pending=code;}
    if(count!=1 || contact!=id || code!=pending) pending=0;
    occupied=true;
    return 0;
  }
};
struct Privacy {
  bool hidden=false,cleared=false;
  template<class Trace> bool protect(bool privatePage,bool live,Trace& trace) {
    if(!suppress(privatePage,live)) return false;
    if(!cleared) {trace=Trace{};cleared=true;}
    return true;
  }
  bool suppress(bool privatePage,bool live) {
    if(!hidden) cleared=false;
    const bool skip=privatePage || hidden;
    hidden=privatePage || (hidden && live);
    return skip;
  }
};
}
