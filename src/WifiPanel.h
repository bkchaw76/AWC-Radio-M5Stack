#pragma once
#include "WifiKeyboard.h"
#include "NowPlaying.h"
#include "DisplayTheme.h"
#include <atomic>
#include <algorithm>
#include <cstdio>
#include <cstring>

namespace radioWifi {
enum class Page : uint8_t { Closed, Home, List, Saved, Options, Forget, Password, Status, Busy, Message };
struct Frame {
  Page page;
  char title[44],note[64],rows[6][64];
  int cursor,keys,masked;
  void line(int i,const char* txt) {snprintf(rows[i],sizeof(rows[i]),"%s",txt);}
};
// PSRAM mailbox. The display worker never sees a password or profile pointer.
struct Panel {
  Frame staging{},pending{},shown{},next{};
  static std::atomic_flag lock;
  static std::atomic<bool> visible;
  bool changed=false,reset=false;
  bool publish() {
    if(lock.test_and_set(std::memory_order_acquire)) return false;
    if(staging.page==Page::Closed) reset=true;
    pending=staging;
    changed=true;
    visible.store(pending.page!=Page::Closed);
    lock.clear(std::memory_order_release);
    return true;
  }
  static void text(const char* s,int x,int y,int width,bool accent=false) {
    auto& d=M5.Display;
    if(!s[0]) return;
    const auto& c=displayTheme::colors();
    d.setTextDatum(middle_left);
    d.setTextSize(1);
    d.setTextColor(accent?c.accent:c.fg,c.bg);
    d.setClipRect(x,y-11,width,23);
    d.drawString(s,x,y,&setupFont(false));
    d.clearClipRect();
  }
  static void button(int x,int y,int width,int height,const char* s,bool selected=false) {
    auto& d=M5.Display;
    const auto& c=displayTheme::colors();
    d.drawRoundRect(x+1,y+1,width-3,height-3,4,selected?c.accent:c.fg);
    text(s,x+6,y+height/2,width-10,selected);
  }
  static void keyboard(const Frame& f) {
    for(int r=0;r<3;++r) for(int i=0;i<10;++i) {
      const char key[]={Keyboard::key(f.keys,r,i),0};
      button(i*32,54+r*36,32,36,key);
    }
    button(0,162,80,36,f.keys>=2?"More":"Shift");
    button(80,162,80,36,f.keys>=2?"ABC":"123");
    button(160,162,80,36,"Space");
    button(240,162,80,36,"Delete");
  }
  // loopTask before radio startup, then exclusively the display task.
  void draw() {
    if(lock.test_and_set(std::memory_order_acquire)) return;
    const bool update=changed;
    if(update) {next=pending;changed=false;}
    if(reset) {shown.page=Page::Closed;reset=false;}
    lock.clear(std::memory_order_release);
    if(!update || next.page==Page::Closed) return;
    auto& d=M5.Display;
    const auto bg=displayTheme::colors().bg;
    const bool full=next.page!=shown.page || strcmp(shown.title,next.title);
    if(full) {
      d.fillScreen(bg);
      text(next.title,8,13,304,true);
    }
    if(full || strcmp(next.note,shown.note)) {
      d.fillRect(0,26,320,26,bg);
      text(next.note,8,39,304);
    }
    if(next.page==Page::Password) {
      if(full || next.keys!=shown.keys) {
        d.fillRect(0,54,320,144,bg);
        keyboard(next);
      }
      if(full || next.cursor!=shown.cursor) {
        button(0,198,160,34,"Cancel",next.cursor==0);
        button(160,198,160,34,"Connect",next.cursor==1);
      }
    } else {
      for(int i=0;i<6;++i) {
        const bool on=i==next.cursor;
        if(!full && on==(shown.cursor==i) && !strcmp(next.rows[i],shown.rows[i])) continue;
        const int y=53+27*i;
        d.fillRect(0,y,320,27,bg);
        if(on) d.drawRoundRect(4,y,312,26,4,displayTheme::colors().accent);
        char* suffix=strchr(next.rows[i],'\t');
        if(suffix) {
          *suffix=0;
          text(next.rows[i],9,y+13,158);
          *suffix='\t';
          text(suffix+1,169,y+13,142);
        } else text(next.rows[i],9,y+13,302);
      }
      if(full) text("A/C Move   B Select   Hold B Back",7,228,306);
    }
    shown=next;
  }
};
}
