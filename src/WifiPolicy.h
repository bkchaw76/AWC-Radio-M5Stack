#pragma once
#include "WifiProfiles.h"

namespace radioWifi {
struct Gate {
  bool started=false;
  bool claim(bool associated,bool server) {
    if(started || !associated || !server) return false;
    return started=true;
  }
};
inline bool permitRecovery(bool managing,bool connected,bool wasConnected,
                           uint32_t now,uint32_t& downSince,uint32_t timeout) {
  if(managing || connected) {
    downSince=connected?0:now;
    return false;
  }
  return wasConnected && now-downSince>=timeout;
}
inline bool canResume(bool playing,bool reachable,bool output,bool held) {
  return playing && reachable && output && !held;
}
inline bool workersReady(unsigned ticket,unsigned http,unsigned display,bool boundary) {
  return ticket && ticket==http && ticket==display && !boundary;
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
  bool pending=false, stopping=false, quarantine=false;
  uint32_t before=0, stopAt=0;
  bool start(uint32_t serial) {
    if(pending || quarantine) return false;
    before=serial;
    stopping=false;
    return pending=true;
  }
  bool stop(uint32_t now) {
    if(!pending || stopping) return false;
    stopAt=now;
    return stopping=true;
  }
  bool take(uint32_t serial) {
    if(!pending || before==serial) return false;
    pending=false;
    return true;
  }
  bool lost(uint32_t now) const {
    return pending && stopping && now-stopAt>=1000;
  }
  void retire() { pending=false; quarantine=true; }
  void late(uint32_t serial) { if(quarantine && before!=serial) quarantine=false; }
};
}
