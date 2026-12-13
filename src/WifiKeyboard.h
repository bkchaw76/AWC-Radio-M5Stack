#pragma once
#include <stdint.h>
#include <string.h>

namespace radioWifi {
// Only the displayable characters cross the task boundary. The display
// worker erases this transient copy before retaining any frame state.
struct PasswordField {
  char value[65];
  uint8_t count;
  bool visible,brief;
  uint32_t typedAt,revision;
  int caretX() const {return 5+(count>16?7:14)*(count>32?count-32:count);}
  int caretY() const {return count>16?(count>32?45:33):39;}
  void clearText() {
    volatile char* out=value;
    for(size_t i=0;i<sizeof(value);++i) out[i]=0;
  }
  bool expire(uint32_t now) {
    if(!brief || now-typedAt<1000u) return false;
    brief=false;
    if(count) value[count-1]='*';
    return true;
  }
};

struct Keyboard {
  enum { Shift=1, Erase, Symbols, Space, Cancel, Join, Eye };
  bool visible=false,brief=false;
  uint32_t typedAt=0,revision=0;
  void reset() {
    const uint32_t next=revision+1;
    *this=Keyboard{};
    revision=next;
  }
  bool expire(uint32_t now) {
    if(!brief || now-typedAt<1000u) return false;
    brief=false;
    ++revision;
    return true;
  }
  void format(PasswordField& out,const char* keyText,uint32_t now) const {
    out.clearText();
    out.count=uint8_t(strlen(keyText));
    out.visible=visible;
    out.brief=brief && now-typedAt<1000u;
    out.typedAt=typedAt;
    out.revision=revision;
    for(unsigned i=0;i<out.count;++i)
      out.value[i]=(visible || (out.brief && i+1u==out.count))?keyText[i]:'*';
  }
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
    if(x>=276 && x<320 && y>=26 && y<54) return Eye;
    if(x<0 || x>=320 || y<54 || y>=232) return 0;
    if(y<162) return key(page,(y-54)/36,x/32);
    if(y<198) return x<80?Shift:x<160?Symbols:x<240?Space:Erase;
    return x<160?Cancel:Join;
  }
  void type(int code,char* keyText,uint32_t now) {
    size_t n=strlen(keyText);
    if(code==Symbols) page=page>=2?0:2;
    else if(code==Shift) page^=1;
    else if(code==Eye) {
      visible=!visible;
      brief=false;
      ++revision;
    } else if(code==Erase) {
      brief=false;
      if(n) {keyText[n-1]=0;++revision;}
    }
    else if((code>=32 || code==Space) && n<64) {
      keyText[n]=code==Space?' ':char(code);
      keyText[n+1]=0;
      typedAt=now;
      brief=!visible;
      ++revision;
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
