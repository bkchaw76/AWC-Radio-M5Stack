#include "SetupModel.h"
#include "DisplayTheme.h"
#include <cassert>
#include <cstdio>
#include <initializer_list>

int main() {
  using namespace setupUi;
  static_assert(unsigned(Item::Bluetooth)==0 && unsigned(Item::Speaker)==1,"Output mapping");
  static_assert(unsigned(Item::Count)==7+AWC_UDP_ARTWORK,"Menu size");
  assert(!info(Item::Theme));
  assert(step(Item::Theme,false,false)==Item::Power);
  assert(step(Item::Power,true,false)==Item::Theme);
  assert(step(Item::Theme,true,false)==(AWC_UDP_ARTWORK?Item::Artwork:Item::Speaker));
  assert(step(Item::Speaker,false,false)==(AWC_UDP_ARTWORK?Item::Artwork:Item::Theme));

  displayTheme::Preference pref;
  pref.restore(255);
  assert(!pref.selected && !pref.due(10000,false));
  pref.restore(0);
  assert(!displayTheme::apply(pref.selected));
  assert(strstr(displayTheme::label(),"Dark"));
  pref.toggle(5);
  assert(displayTheme::apply(pref.selected));
  assert(!displayTheme::apply(pref.selected));
  assert(strstr(displayTheme::label(),"Light"));
  assert(!pref.due(1504,false) && !pref.due(1505,true));
  pref.toggle(1005);
  assert(!pref.due(4000,false)); // Back to saved value before committing.
  pref.toggle(UINT32_MAX-99);
  assert(pref.due(1400,false));
  pref.finished(1400,false);
  assert(!pref.due(6399,false) && pref.due(6400,false));
  pref.finished(6400,true);
  assert(!pref.due(20000,false));
  displayTheme::Preference reboot;
  reboot.restore(pref.write.saved);
  assert(reboot.selected && !reboot.due(10000,false));
  for(bool useLight : {true,false}) {
    displayTheme::apply(useLight);
    const auto& p=displayTheme::colors();
    assert(p.bg==(useLight?0xffff:0) && p.fg==(useLight?0:0xffff));
    assert(volumeUi::lightSurface(p.surface)==useLight);
    assert(p.spectrum==0x045f);
    assert(p.disc==(useLight?0x0295:0x045f));
    for(auto ink : {p.fg,p.secondary,p.accent})
      assert(volumeUi::lightSurface(ink)!=useLight);
    assert(p.track!=p.accent && p.border!=p.surface);
  }
  assert(!info(Item::Speaker) && !info(Item::Artwork) && !info(Item::Count));
  assert(step(Item::Bluetooth,true,false)==Item::Version);
  assert(step(Item::Link,false,false)==Item::Version);
  assert(step(Item::Version,true,false)==Item::Link);
  assert(step(Item::Version,false,false)==Item::Bluetooth);
  assert(!info(Item::Version) && step(Item::Link,false,true)==Item::Power);
  assert(!strcmp(title(Item::Version),"Firmware version") && *firmwareVersion);
  assert(step(Item::Power,true,true)==Item::Link);
  for (bool back : {true,false}) {
    Item item=Item::Power;
    for(int i=0;i<3;++i){
      item=step(item,back,true);
      assert(info(item));
    }
    assert(item==Item::Power);
  }
  Cadence clock;
  assert(!clock.due(Item::Count,0));
  assert(clock.due(Item::Power,1));
  assert(!clock.due(Item::Power,1000));
  assert(clock.due(Item::Power,1001));
  assert(clock.due(Item::Network,1010));
  assert(!clock.due(Item::Count,2000));
  assert(clock.due(Item::Network,2010));
  assert(clock.due(Item::Link,UINT32_MAX-100));
  assert(!clock.due(Item::Link,898));
  assert(clock.due(Item::Link,899));
  Peer peer;
  const uint8_t a[6]={1,2,3,4,5,6}, b[6]={1,2,3,4,5,7};
  peer.remember(a,"Receiver");
  assert(!peer.known() && !strcmp(peer.label(),"N/A"));
  peer.connection(a);
  assert(!strcmp(peer.label(),"Receiver"));
  peer.connection(nullptr);
  assert(!peer.known());
  peer.connection(b);
  assert(peer.known() && !strcmp(peer.label(),"N/A"));
  peer.connection(a);
  assert(!strcmp(peer.label(),"Receiver"));
  assert(bars(-55)==4 && bars(-67)==3 && bars(-78)==2 && bars(-89)==1);
  puts("PASS Setup navigation, sample cadence and connected identity");
}
