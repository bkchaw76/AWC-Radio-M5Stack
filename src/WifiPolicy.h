#pragma once
#include "WifiProfiles.h"

namespace radioWifi {
enum class Startup { Uninitialized, Initializing, Ready, Failed };
// A successful stage is never entered twice, even when a later step fails.
struct Bootstrap {
  Startup state=Startup::Uninitialized;
  enum Stage { Catalogue, Bind, Buffers, Output, Codec, Workers, Done } next=Catalogue;
  template<class Step> bool run(Step step) {
    if(state==Startup::Ready) return true;
    if(state==Startup::Initializing) return false;
    state=Startup::Initializing;
    while(next!=Done) {
      if(!step(next)) {state=Startup::Failed;return false;}
      next=static_cast<Stage>(int(next)+1);
    }
    state=Startup::Ready;
    return true;
  }
};
struct RecoveryTimer {
  bool deferred=false;
  bool due(bool managing,bool connected,bool wasConnected,
           uint32_t now,uint32_t& downSince,uint32_t timeout) {
    if(connected) {deferred=false;downSince=0;return false;}
    if(managing) {deferred=true;return false;}
    if(deferred) {deferred=false;downSince=now;return false;}
    return wasConnected && now-downSince>=timeout;
  }
};
inline bool canResume(bool playing,bool reachable,bool output,bool held) {
  return playing && reachable && output && !held;
}
template<class Ticket,class Flag>
bool workersReady(const Ticket& hold,const Ticket& http,const Ticket& display,const Flag& boundary) {
  const unsigned ticket=hold.load();
  // The HTTP worker publishes its boundary BEFORE its acknowledgement.
  return ticket && http.load()==ticket && display.load()==ticket &&
         !boundary.load() && hold.load()==ticket;
}
struct Attempt {
  uint32_t start=0, baseline=0;
  void begin(uint32_t now,uint32_t events) { start=now; baseline=events; }
  bool expired(uint32_t now) const {return now-start>=20000;}
  bool accept(uint32_t events,bool ip,bool matching) const {
    return events && ip && matching && events!=baseline;
  }
};
struct Result {
  char ssid[33];
  int8_t rssi;
  Security security;
  uint8_t auth;
};
struct Results {
  static constexpr int capacity=24;
  int count=0;
  Result items[capacity];
  void add(const Result& item) {
    if(!item.ssid[0]) return;
    int pos=0;
    for(;pos<count;++pos)
      if(!strcmp(items[pos].ssid,item.ssid) && items[pos].auth==item.auth) break;
    if(pos<count && items[pos].rssi>=item.rssi) return;
    if(pos==capacity) {
      if(items[capacity-1].rssi>=item.rssi) return;
      --pos;
    } else if(pos==count) ++count;
    while(pos && items[pos-1].rssi<item.rssi) {
      items[pos]=items[pos-1];
      --pos;
    }
    items[pos]=item;
  }
};
inline bool scanMemory(unsigned freeBytes,unsigned largest,bool starting) {
  return freeBytes >= (starting?24576u:16384u) && largest >= (starting?12288u:8192u);
}
// There is no request cookie in the IDF async scan callback. Serialize
// ownership, including the interval between stop and its late DONE event.
struct ScanLease {
  bool pending=false, stopping=false, dirty=false;
  uint32_t before=0, fence=0;
  bool blocked() const {return pending || dirty;}
  bool start(uint32_t serial) {
    if(blocked()) return false;
    before=serial;
    stopping=false;
    fence=0;
    return pending=true;
  }
  bool take(uint32_t serial) {
    if(!pending || before==serial) return false;
    pending=false;
    dirty=true;
    return true;
  }
  // A successful stop is a driver barrier. Retire any queued DONE via
  // both event queues before clearing. Failed stops MUST retry or see DONE.
  template<class Driver> bool cleanup(Driver& driver,uint32_t serial) {
    if(pending && !take(serial)) {
      if(!stopping) {
        if(!driver.stop()) return false;
        stopping=true;
      }
      if(!fence) fence=driver.mark();
      if(!fence || !driver.passed(fence)) return false;
      pending=false;
      dirty=true;
    }
    if(dirty && driver.clear()) dirty=false;
    return !blocked();
  }
};
}
