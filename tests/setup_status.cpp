#include "SetupModel.h"
#include <cassert>
#include <cstdio>
#include <initializer_list>

int main() {
  using namespace setupUi;
  static_assert(unsigned(Item::Bluetooth)==0 && unsigned(Item::Speaker)==1,"Output mapping");
  static_assert(unsigned(Item::Count)==5+AWC_UDP_ARTWORK,"Menu size");
  assert(!info(Item::Speaker) && !info(Item::Artwork) && !info(Item::Count));
  assert(step(Item::Bluetooth,true,false)==Item::Link);
  assert(step(Item::Link,false,false)==Item::Bluetooth);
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
