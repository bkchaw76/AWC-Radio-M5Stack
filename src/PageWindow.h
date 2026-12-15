#pragma once
#include <stdint.h>

namespace radioBt {
// Single owner (decoder loop). Never pause playback to build a reserve.
struct PageWindow {
  enum : unsigned { Goal=160*1024, Floor=24576, Limit=5300 };
  bool preparing=false,active=false;
  unsigned since=0,initial=0,station=0,session=0;
  unsigned before=0,lowest=0,rxStart=0,rxBase=0,baseAt=0,baseRate=0;
  unsigned elapsed=0,bytes=0,after=0;
  bool wait(unsigned now,bool candidate,bool playing,unsigned fill){
    if(!candidate || !playing || fill>=Goal){preparing=false;return false;}
    if(!preparing){preparing=true;since=now;initial=fill;}
    if(now-since>=1500 || (now-since>=500 && fill<=initial+2048)){
      preparing=false;return false;
    }
    return true;
  }
  void sample(unsigned now,unsigned rx){
    if(active || now-baseAt<1000)return;
    if(baseAt)baseRate=unsigned(uint64_t(rx-rxBase)*1000/(now-baseAt));
    baseAt=now;rxBase=rx;
  }
  void begin(unsigned now,unsigned fill,unsigned revision,unsigned id,unsigned rx){
    active=true;preparing=false;since=now;station=revision;session=id;
    before=lowest=after=fill;rxStart=rx;bytes=elapsed=0;
  }
  bool update(unsigned now,unsigned fill,unsigned revision,unsigned id,unsigned rx,bool ongoing){
    if(!active)return false;
    elapsed=now-since;bytes=rx-rxStart;after=fill;
    if(fill<lowest)lowest=fill;
    if(ongoing && elapsed<Limit && station==revision && session==id)return false;
    active=false;baseAt=now;rxBase=rx;
    return true;
  }
  static bool safe(unsigned fill){return fill>Floor && fill<=262144;}
};
}
