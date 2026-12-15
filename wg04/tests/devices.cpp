#include "BtMenu.h"
#include <cassert>
#include <cstdio>
#include <string>

using namespace radioBt;
static Device device(uint8_t suffix,const char* text){
  Device d;
  d.id.bytes[5]=suffix;
  d.rename(reinterpret_cast<const uint8_t*>(text),strlen(text));
  return d;
}
static void discovery(){
  Policy p;
  p.restore();
  Screen s;
  Menu m;
  m.open();
  m.draw(p,s,0,false,false);
  assert(!s.enabled && !strcmp(s.status,"Disabled"));
  assert(p.poll(0,true,true,false)==Op::None);
  m.input(p,false,false,true);
  assert(p.saved.enabled && !p.target.id.valid());
  for(unsigned i=0;i<100;++i){
    p.scan();
    assert(p.poll(1,true,true,false)==Op::Scan);
    Finding f;
    f.device=device(1,"Name first");
    assert(!p.list.add(f,0));
    f.device=device(1,"");
    f.cod(0x040414);
    assert(p.list.add(f,0) && !strcmp(p.list.rows[0].name,"Name first"));
    assert(p.list.add(f,0) && p.list.count==1);
    f.device=device(2,"");
    const uint8_t eir[]={3,3,11,17,5,9,'B','u','d','s',0};
    f.eir(eir,sizeof(eir));
    assert(f.sink && p.list.add(f,0) && !strcmp(p.list.rows[1].name,"Buds"));
    Finding non;
    non.device=device(99,"Phone");
    non.cod(0x0200);
    assert(!p.list.add(non,0));
    const uint8_t different[]={3,3,10,17,255,0};
    non.cod(0x040414);non.eir(different,sizeof(different));
    assert(!p.list.add(non,0));
    for(unsigned j=3;j<40;++j){
      f.device=device(uint8_t(j),"");
      assert(p.list.add(f,0)==(j<=maxResults));
    }
    m.draw(p,s,5000,false,false);
    assert(!strcmp(s.status,"Searching") && p.list.count==maxResults);
    m.input(p,true,false,false);
    m.draw(p,s,5001,false,false);
    assert(s.selected==6 && !strncmp(s.rows[6].label,"Unnamed",7));
    m.input(p,false,true,false);
    p.cancelScan(false);
    assert(p.poll(5010,true,true,false)==Op::Cancel);
    assert(p.poll(8020,true,true,false)==Op::Cancel);
    assert(p.poll(12050,true,true,false)==Op::Cancel);
    assert(p.poll(18050,true,true,false)==Op::None);
    assert(p.phase==Phase::Cancelling);
    p.stopped();
    assert(p.poll(9000,true,true,false)==Op::None);
  }
  p.scan();assert(p.poll(0,true,true,false)==Op::Scan);
  assert(p.poll(12000,true,true,false)==Op::Cancel);
  p.stopped();
  p.scan();assert(p.poll(0,true,true,false)==Op::Scan);
  m.leave(p);
  assert(p.poll(1,true,true,false)==Op::Cancel);
  p.stopped();
  Device longName=device(11,(std::string(62,'a')+"樂").c_str());
  assert(strlen(longName.name)==62);
}
static void links(){
  Policy p;
  Menu menu;
  Screen ui;
  const auto a=device(1,"First"),b=device(2,"Second");
  p.power(true);p.scan();
  assert(p.poll(1,true,true,false)==Op::Scan);
  Finding f;f.sink=true;f.device=a;
  assert(p.list.add(f,0));
  menu.open();
  for(int i=0;i<3;++i)menu.input(p,false,true,false);
  menu.input(p,false,false,true);
  assert(menu.page==Menu::Actions);
  menu.input(p,false,false,true);
  assert(p.target.id==a.id);
  assert(p.poll(5,true,true,false)==Op::Cancel);
  assert(p.poll(6,true,true,false)==Op::None);
  p.stopped();
  assert(p.poll(7,true,true,false)==Op::Connect);
  assert(p.saved.count==0);
  p.linked(9);
  assert(p.saved.valid() && p.active() && p.saved.last==a.id);
  menu.draw(p,ui,10,true,false);assert(!strcmp(ui.status,"First"));
  menu.draw(p,ui,11,false,false);assert(strcmp(ui.status,"First"));
  assert(p.poll(26000,true,true,true)==Op::None);
  for(unsigned i=0;i<50;++i){
    const auto next=i%2?a:b;
    p.choose(next);
    assert(p.poll(27000,true,true,true)==Op::Disconnect);
    p.linked(27001); // late CONNECTED must not supersede the pending selection
    assert(!p.active() && p.poll(27003,true,true,false)==Op::None);
    p.gone(27004);
    assert(!p.losses && p.poll(27005,true,true,false)==Op::Connect);
    p.linked(27008);
    assert(p.active() && p.current.id==next.id && p.saved.last==next.id);
  }
  assert(p.saved.count==2);
  p.gone(0xfffffff0);
  assert(p.losses==1 && p.poll(10,true,true,false)==Op::None);
  assert(p.poll(3000,true,false,false)==Op::None);
  assert(p.poll(3002,true,true,false)==Op::Connect);
  p.linked(3003);p.disconnect();
  assert(p.poll(3004,true,true,true)==Op::Disconnect);
  p.gone(3005);
  assert(p.poll(99999,true,true,false)==Op::None && p.losses==1);
  Policy boot;
  memcpy(&boot.saved,&p.saved,sizeof(Store)); // exact NVS blob
  assert(boot.saved.valid());
  boot.restore();
  assert(boot.target.id==a.id && !strcmp(boot.target.name,"First"));
  assert(boot.poll(1,false,true,false)==Op::None);
  assert(boot.poll(2,true,true,false)==Op::Connect);
  assert(boot.poll(22002,true,true,false)==Op::Disconnect);
  boot.gone(22005);
  assert(boot.poll(26000,true,true,false)==Op::Connect);
  boot.linked(26005);boot.forget(b.id);
  assert(boot.poll(26006,true,true,true)==Op::Remove);
  boot.removed(false);assert(boot.active() && boot.saved.count==2);
  boot.forget(b.id);
  assert(boot.poll(26007,true,true,true)==Op::Remove);
  boot.removed(true);assert(boot.active() && boot.saved.count==1);
  boot.forget(a.id);
  assert(boot.poll(26008,true,true,true)==Op::Disconnect);
  boot.gone(26009);
  assert(boot.poll(26010,true,true,false)==Op::Remove);
  boot.removed(true);
  assert(!boot.saved.count && !boot.saved.last.valid() && !boot.target.id.valid());
  boot.power(false);
  assert(boot.poll(99999,true,true,false)==Op::None);
  boot.saved.count=255;assert(!boot.saved.valid());
}
static void failures(){
  Policy p;
  auto speaker=device(1,"Headphones");
  p.power(true);p.choose(speaker);
  assert(p.poll(1,true,true,false)==Op::Connect);
  p.gone(2);
  assert(!p.saved.count && !p.target.id.valid());
  p.choose(speaker);
  assert(p.poll(3,true,true,false)==Op::Connect);
  p.power(false);p.linked(4);
  assert(!p.active() && !p.saved.count);
  assert(p.poll(5,true,true,false)==Op::Disconnect);
  p.gone(6);
  assert(p.poll(80000,true,true,false)==Op::None);
  for(unsigned i=1;i<=maxSaved;++i)assert(p.saved.remember(device(uint8_t(i),"same name")));
  assert(!p.saved.remember(device(9,"other")) && p.saved.valid());
  p.power(true);p.restore();p.scan();
  assert(p.poll(9,true,true,false)==Op::Scan);
  assert(p.poll(10,true,false,false)==Op::Cancel);
  p.stopped();p.cancelScan(true);
  assert(p.poll(11,true,true,false)==Op::Connect);
}
int main(){
  discovery();links();failures();
  printf("PASS WG.04 discovery, stop fence, pairing, switching, late events, NVS and reconnect. Policy=%zu Screen=%zu\n",sizeof(Policy),sizeof(Screen));
}
