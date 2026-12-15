#include "Policy.h"
#include "SetupModel.h"
#include <cassert>
#include <cstdio>
#include <initializer_list>

int main() {
    using namespace wg02;
    for(unsigned i=0;i<256;++i)
        assert(homeCandidate(0xc0a80042u+(i<<8))==(i==8 || i==30 || i==40));
    assert(!homeCandidate(0xac140a02));
    assert(radio(0xc0a80808,8088) && !radio(0xc0a80808,8089) && !radio(0xc0a80807,8088));
    assert(selectRoute(false,true)==Lan && selectRoute(false,false)==Remote);
    for(bool on:{true,false}) for(bool link:{true,false}) {
        assert(ready(selectRoute(true,true),on,link));
        assert(ready(selectRoute(true,false),on,link));
        assert(ready(Lan,on,link) && !ready(Idle,on,link));
        assert(ready(Remote,on,link)==(on && link));
        assert(!liveEpoch(1,2,Remote,on) && !liveEpoch(1,1,Public,on));
        assert(liveEpoch(1,1,Remote,on)==on);
    }
    Backoff wifi,tunnel;
    for(unsigned expected:{2000u,4000u,8000u,16000u,32000u,32000u}) assert(tunnel.take()==expected);
    assert(wifi.take()==2000 && tunnel.take()==32000);
    tunnel.reset();
    assert(tunnel.take()==2000 && wifi.take()==4000);
    assert(!clockReady(0) && !clockReady(1704067199) && clockReady(1704067200));
    assert(!refresh(119999,0,119000) && refresh(120000,0,119000));
    assert(refresh(15100,100,100) && due(1,UINT32_MAX) && !due(UINT32_MAX,1));
    assert(publicHost("28323.live.streamtheworld.com",80));
    assert(!publicHost("other.example",80) && !publicHost("playerservices.streamtheworld.com",443));
    for(const auto& station:publicStations) assert(direct(station.name)==station.url);
    assert(!direct("Emotion 98.3"));
    using setupUi::Item;
    assert(setupUi::step(Item::Speaker,false,false)==Item::WireGuard);
    assert(setupUi::step(Item::Theme,true,false)==Item::WireGuard);
    assert(setupUi::step(Item::WireGuard,true,false)==Item::Speaker);
    assert(setupUi::step(Item::WireGuard,false,false)==Item::Theme);
    assert(!setupUi::info(Item::WireGuard));
    assert(!strcmp(settingLabel(true),"WireGuard (on)"));
    assert(!strcmp(settingLabel(false),"WireGuard (off)"));
    assert(!strcmp(label(Disabled),"Disabled") && !strcmp(label(Connecting),"Connecting"));
    assert(!strcmp(label(Connected),"Connected") && !strcmp(label(Disconnected),"Disconnected"));
    puts("PASS WG.02 routing, stale epochs, rekey timing, Setup navigation, preference and status");
}
