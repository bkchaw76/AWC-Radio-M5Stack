#pragma once
#include <stdint.h>
#include <string.h>
#include <strings.h>

namespace wg02 {
enum Route : unsigned { Idle, Public, Lan, Remote };
enum Status : unsigned { Disabled, Disconnected, Connecting, Connected };
inline const char* label(Status value) {
    switch(value) {
        case Disabled: return "Disabled";
        case Connecting: return "Connecting";
        case Connected: return "Connected";
        default: return "Disconnected";
    }
}
inline bool homeCandidate(uint32_t ip) {
    const unsigned subnet=ip>>8;
    return subnet==0xc0a808 || subnet==0xc0a81e || subnet==0xc0a828;
}
inline Route selectRoute(bool internet,bool home) {
    return internet?Public:home?Lan:Remote;
}
inline bool radio(uint32_t ip,unsigned port) {
    return ip==0xc0a80808 && port==8088;
}
inline bool ready(Route r,bool enabled,bool linked) {
    return r==Public || r==Lan || (r==Remote && enabled && linked);
}
// Public audio stays on Wi-Fi. Its private side channel can need the VPN.
inline bool needsTunnel(Route r,bool lan) {return r==Remote || (r==Public && !lan);}
inline bool liveEpoch(unsigned expected,unsigned current,Route r,bool on) {
    return expected && current==expected && r==Remote && on;
}
inline bool publicHost(const char* host,unsigned port) {
    if(!host || port!=80) return false;
    constexpr char suffix[]=".live.streamtheworld.com";
    const size_t n=strlen(host);
    return !strcasecmp(host,"playerservices.streamtheworld.com") ||
        (n>=sizeof(suffix) && !strcasecmp(host+n-(sizeof(suffix)-1),suffix));
}
constexpr unsigned remoteTarget=100*1024;
inline unsigned prefill(bool remote,unsigned localTarget) {return remote?remoteTarget:localTarget;}
inline bool currentLink(unsigned wanted,unsigned bound,unsigned session) {
    return wanted && wanted==bound && wanted==session;
}
inline bool shouldRevoke(bool internet,bool lan,bool on) {return !internet && !lan && !on;}
inline bool publicAddress(uint32_t ip) {
    const unsigned a=ip>>24,b=(ip>>16)&255;
    return a && a!=10 && a!=127 && a<224 && !(a==172 && b>=16 && b<=31) &&
           !(a==192 && b==168) && !(a==169 && b==254) && !(a==100 && b>=64 && b<=127);
}
struct HttpRetry {
    uint32_t start=0, wait=0;
    bool dueNow(uint32_t now) const {return now-start>=wait;}
    void reset() {wait=0;}
    void failed(uint32_t now) {
        start=now;
        wait=!wait?250:wait>=1500?3000:wait*2;
    }
};
inline bool due(uint32_t now,uint32_t deadline) {return int32_t(now-deadline)>=0;}
struct Backoff {
    uint32_t wait=2000;
    uint32_t take() {
        const uint32_t current=wait;
        if(wait<32000) wait*=2;
        return current;
    }
    void reset() {wait=2000;}
};
inline bool clockReady(int64_t seconds) {return seconds>=1704067200;}
inline bool refresh(uint32_t now,uint32_t created,uint32_t rx) {
    return now-created>=120000 || now-rx>=15000;
}
struct Station {const char *name,*url;};
#define AWC_MOUNT(name,id) {name,"http://playerservices.streamtheworld.com/api/livestream-redirect/" id ".aac"}
static const Station publicStations[]={
    AWC_MOUNT("CLASS 95","CLASS95AAC"),AWC_MOUNT("GOLD 905","GOLD905AAC"),
    AWC_MOUNT("987","987FMAAC"),AWC_MOUNT("Symphony 924","SYMPHONY924AAC"),
    AWC_MOUNT("YES 933","YES933AAC"),AWC_MOUNT("CAPITAL 958","CAPITAL958FMAAC"),
    AWC_MOUNT("LOVE 972","LOVE972FMAAC")
};
#undef AWC_MOUNT
inline const char* direct(const char* name) {
    for(const auto& item:publicStations) if(name && !strcmp(item.name,name)) return item.url;
    return nullptr;
}
inline const char* settingLabel(bool on) {
    return on ? "WireGuard (on)" : "WireGuard (off)";
}
}
