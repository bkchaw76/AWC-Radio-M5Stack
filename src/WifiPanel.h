#pragma once
#include "WifiFrame.h"
#include "NowPlaying.h"
#include "DisplayTheme.h"
#include <atomic>
#include <algorithm>
#include <cstdio>
#include <cstring>

namespace radioWifi {
// No credential pointers cross this PSRAM mailbox.
struct Panel {
  Frame staging{},pending{},shown{},next{};
  static std::atomic_flag lock;
  static std::atomic<bool> visible;
  bool changed=false,reset=false;
  bool publish() {
    if(lock.test_and_set(std::memory_order_acquire)) return false;
    if(staging.page==Page::Closed) reset=true;
    pending.scrub();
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
  void passwordField(const Frame& f,bool full) {
    auto& d=M5.Display;
    const auto& c=displayTheme::colors();
    const auto& field=f.password;
    d.startWrite();
    const bool recount=full || field.count!=shown.password.count;
    const bool toggle=full || field.visible!=shown.password.visible;
    // If frames coalesced, redraw the entire value from this snapshot.
    const bool tail=!toggle && !f.note[0] && !shown.note[0] &&
        (field.count>16)==(shown.password.count>16) &&
        field.revision-shown.password.revision==1;
    const int first=tail?std::max(0,std::min<int>(field.count,shown.password.count)-1):0;
    if(!tail) d.fillRect(0,26,232,26,c.bg);
    if(f.note[0]) text(f.note,6,39,221,true);
    else {
      // A fixed pitch keeps spaces and the end caret visible. Two compact
      // rows fit the full 64-character key, including wide ASCII glyphs.
      const bool compact=field.count>16;
      const int pitch=compact?7:14;
      d.setTextDatum(middle_left);
      d.setTextSize(compact?1:2);
      d.setTextColor(c.fg,c.bg);
      char glyph[2]={};
      if(tail) {
        // Clear the old caret, last glyph and any erased character.
        const auto& old=shown.password;
        d.fillRect(old.caretX(),old.caretY()-(compact?5:9),2,compact?10:18,c.bg);
        for(int i=first;i<std::max<int>(field.count,old.count);++i)
          d.fillRect(5+pitch*(i%32),compact?(i<32?27:39):29,pitch,compact?12:20,c.bg);
      }
      for(int i=first;i<field.count;++i) {
        glyph[0]=field.value[i];
        d.drawString(glyph,5+pitch*(i%32),compact?(i<32?33:45):39,&fonts::Font0);
      }
      *static_cast<volatile char*>(glyph)=0;
      d.setTextSize(1);
      d.fillRect(field.caretX(),field.caretY()-(compact?5:9),2,compact?10:18,c.accent);
    }
    if(recount) {
      char count[8];
      snprintf(count,sizeof(count),"%u/64",unsigned(field.count));
      d.fillRect(232,26,44,26,c.bg);
      text(count,233,39,43);
    }
    if(toggle) {
      const auto ink=field.visible?c.accent:c.fg;
      d.fillRect(276,26,44,26,c.bg);
      d.drawEllipse(298,39,12,7,ink);
      d.fillCircle(298,39,3,ink);
      if(!field.visible) {
        d.drawLine(287,29,309,49,c.bg);
        d.drawLine(287,30,309,50,ink);
      }
    }
    d.endWrite();
  }
  // loopTask before radio startup, then exclusively the display task.
  void draw() {
    if(lock.test_and_set(std::memory_order_acquire)) return;
    const bool update=changed;
    if(update) {next=pending;pending.scrub();changed=false;}
    if(reset) {shown.page=Page::Closed;reset=false;}
    lock.clear(std::memory_order_release);
    if(!update || next.page==Page::Closed) return;
    auto& d=M5.Display;
    const auto bg=displayTheme::colors().bg;
    const bool full=next.page!=shown.page || next.remoteField!=shown.remoteField || strcmp(shown.title,next.title);
    if(full) {
      d.fillScreen(bg);
      text(next.title,8,13,304,true);
    }
    if(next.page!=Page::Password && (full || strcmp(next.note,shown.note))) {
      d.fillRect(0,26,320,26,bg);
      if(next.page==Page::Remote && !strcmp(next.note,lowAudio)) {
        static_assert((sizeof(lowAudio)-1)*6<=304,"Keep the complete retry notice visible");
        d.setTextDatum(middle_left);
        d.setTextSize(1);
        d.setTextColor(displayTheme::colors().fg,bg);
        d.drawString(next.note,8,39,&fonts::Font0);
      } else text(next.note,8,39,304);
    }
    if(next.page==Page::Password) {
      next.password.expire(millis()); // a queued frame may already be stale
      if(full || next.password.revision!=shown.password.revision ||
         next.password.brief!=shown.password.brief || strcmp(next.note,shown.note))
        passwordField(next,full);
      next.scrub(); // shown retains only non-secret display state
      if(full || next.keys!=shown.keys) {
        d.fillRect(0,54,320,144,bg);
        keyboard(next);
      }
      if(full || next.cursor!=shown.cursor) {
        button(0,198,160,34,"Cancel",next.cursor==0);
        button(160,198,160,34,next.remoteField?"Done":"Connect",next.cursor==1);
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
