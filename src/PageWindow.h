#pragma once
#include <stdint.h>

namespace radioBt {
// Single owner (decoder loop). Never pause playback to build a reserve.
// HTTP/UDP priority has a shorter lifetime than the A2DP attempt.
// Never treat a network fence or a priority deadline as a controller result.
struct PageWindow {
  enum : unsigned { Goal=160*1024, Floor=24576, Limit=5300 };
  bool preparing=false,active=false;
  unsigned since=0,initial=0,station=0,session=0;
  unsigned before=0,lowest=0,rxStart=0,rxBase=0,baseAt=0,baseRate=0;
  unsigned elapsed=0,bytes=0,after=0;
  const char* releaseReason(unsigned now,unsigned revision,unsigned id,bool cancelled,
                            bool unavailable,bool boundary,int acl,bool linked,bool ended) const {
    if(cancelled)return "cancel";
    if(acl>=0)return "acl";
    if(ended)return "profile-down";
    if(linked)return "profile-up";
    if(unavailable)return "wifi";
    if(revision!=station)return "station";
    if(id!=session)return "session";
    if(boundary)return "boundary";
    if(now-since>=Limit)return "guard";
    return nullptr;
  }
  // A profile can fail before BTC dispatches the ACL result. Fence a
  // follow-up dial for the remainder of the original paging interval.
  static bool draining(unsigned now,unsigned dialAt,bool pending){
    return pending && now-dialAt<Limit;
  }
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
