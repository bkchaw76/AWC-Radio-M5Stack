#pragma once
#include "BtPairing.h"
#include <stdio.h>

namespace radioBt {
struct Line {
  char label[64]{},value[24]{};
};
struct Screen {
  bool open=false,enabled=false,connected=false;
  char status[64]{},heading[48]{};
  unsigned selected=0,prompt=0,history=0;
  bool details=false,timeline=false;
  Line rows[7]{};
};
inline void copyText(char* out,size_t len,const char* text) {
  size_t n=strlen(text);
  if(n>=len)n=len-1;
  memcpy(out,text,n);out[n]=0;
}
inline void label(char (&text)[64],const Device& d) {
  if(*d.name)copyText(text,sizeof(text),d.name);
  else snprintf(text,sizeof(text),"Unnamed %02X%02X",unsigned(d.id.bytes[4]),unsigned(d.id.bytes[5]));
}
struct Menu {
  enum Page { Closed, Devices, Actions, Confirm, Diagnostics, Timeline } page=Closed;
  unsigned cursor=0,previous=0,pages=1;
  Device chosen;
  void open(){page=Devices;cursor=0;}
  void leave(Policy& p){
    p.cancelScan(true);page=Closed;cursor=0;
  }
  bool busy(const Policy& p) const {return p.pendingScan || p.scanning();}
  bool existing(const Policy& p) const {return p.saved.find(chosen.id)>=0;}
  unsigned size(const Policy& p) const {
    if(page==Diagnostics)return Archive::Count+1;
    if(page==Devices)return 4+p.list.count;
    if(page==Timeline)return pages;
    if(page==Actions)return 4;
    return 2;
  }
  void input(Policy& p,bool a,bool c,bool b) {
    const unsigned n=size(p);
    if(cursor>=n)cursor=0;
    if(a || c){cursor=(cursor+(a?n-1:1))%n;return;}
    if(!b)return;
    if(page==Timeline){page=Diagnostics;cursor=0;return;}
    if(page==Diagnostics){
      if(!cursor){page=Timeline;return;}
      page=Devices;cursor=2;return;
    }
    if(page==Devices){
      if(cursor==0)p.power(!p.saved.enabled);
      else if(cursor==1){
        if(busy(p))p.cancelScan(false);
        else {
          if(!p.saved.enabled)p.power(true);
          p.scan();
        }
      }else if(cursor==2){page=Diagnostics;cursor=0;}
      else if(cursor==3)leave(p);
      else {chosen=p.list.rows[cursor-4];previous=cursor;cursor=0;page=Actions;}
    }else if(page==Actions){
      if(cursor==0){
        if(p.target.id==chosen.id)p.disconnect();
        else {
          if(!p.saved.enabled)p.power(true);
          p.choose(chosen);
        }
      }else if(cursor==2){
        if(!p.saved.enabled)p.power(true);
        p.choose(chosen,true);
      }else if(cursor==1){
        page=Confirm;cursor=0;return;
      }
      page=Devices;cursor=previous;
    }else if(page==Confirm){
      if(cursor==1)p.forget(chosen.id);
      page=Devices;cursor=0;
    }
  }
  void draw(const Policy& p,Screen& s,uint32_t now,bool linked,bool starting) const {
    if(s.prompt)wipe(&s,sizeof(s));
    s.timeline=page==Timeline;
    s.details=page==Diagnostics;s.history=s.details?cursor:0;
    s.open=page!=Closed;s.connected=linked;s.enabled=p.saved.enabled;
    if(linked && s.enabled)label(s.status,p.current);
    else copyText(s.status,sizeof(s.status),!s.enabled?"Disabled":busy(p)?"Searching":
        starting || p.phase==Phase::Dialing?"Connecting":"Disconnected");
    if(!s.open || s.details || s.timeline)return;
    const unsigned count=size(p);
    const unsigned pos=cursor<count?cursor:0;
    const unsigned top=pos<7?0:pos-6;
    s.selected=pos-top;
    if(page==Devices){
      if(starting)copyText(s.heading,sizeof(s.heading),"Starting Bluetooth");
      else if(p.phase==Phase::Searching)
        snprintf(s.heading,sizeof(s.heading),"Searching %us   %u found",unsigned((now-p.since)/1000),
          unsigned(available(p)));
      else copyText(s.heading,sizeof(s.heading),*p.notice?p.notice:"Bluetooth devices");
    }else{
      const auto* m=chosen.id.bytes;
      snprintf(s.heading,sizeof(s.heading),"%s%02X:%02X:%02X:%02X:%02X:%02X",page==Confirm?"Forget ":"",
          unsigned(m[0]),unsigned(m[1]),unsigned(m[2]),unsigned(m[3]),unsigned(m[4]),unsigned(m[5]));
    }
    for(unsigned i=0;i<7;++i){
      const unsigned k=i+top;
      auto& line=s.rows[i];
      line.label[0]=line.value[0]=0;
      if(k>=count)continue;
      if(page==Devices && k>=4){
        const auto& d=p.list.rows[k-4];
        label(line.label,d);
        const bool known=p.saved.find(d.id)>=0;
        const char* state=linked && d.id==p.current.id?"Connected":
          p.phase==Phase::Dialing && d.id==p.current.id?"Connecting":
          p.list.seen[k-4]?(known?"Saved / near":"Available"):"Saved";
        copyText(line.value,sizeof(line.value),state);
      }else if(page==Devices){
        if(k==0)copyText(line.value,sizeof(line.value),linked?"Connected":busy(p)?"Searching":
                     starting || p.phase==Phase::Dialing?"Connecting":s.enabled?"On":"Off");
        copyText(line.label,sizeof(line.label),k==0?(s.enabled?"Disable Bluetooth":"Enable Bluetooth"):
                 k==1?(busy(p)?"Cancel scan":"Find devices"):k==2?"Bluetooth Diagnostics":"Back to Setup");
      }else if(page==Confirm){
        copyText(line.label,sizeof(line.label),k?"Forget device":"Cancel");
      }else{
        const char* action=p.target.id==chosen.id?(linked && p.current.id==chosen.id?"Disconnect":"Cancel connection"):
            existing(p)?"Connect":"Pair and connect";
        copyText(line.label,sizeof(line.label),!k?action:k==1?(existing(p)?"Forget...":"Forget bond..."):
                 k==2?"Pair only (car)":"Back");
      }
    }
  }
  unsigned available(const Policy& p) const {
    unsigned count=0;
    for(unsigned i=0;i<p.list.count;++i)count+=unsigned(p.list.seen[i]);
    return count;
  }
};
void init();
bool pairing();
void pairInput(bool a,bool c,bool b,bool back,bool touching);
void rendered(unsigned prompt);
void serviceLog();
bool open();
bool visible();
void input(bool a,bool c,bool b,bool leave);
void disable();
bool enabled();
bool connected();
const Screen* screen();
Screen& painted();
} // namespace radioBt
