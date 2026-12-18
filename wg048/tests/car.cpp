#include <cassert>
#include <cstdio>
#include "BtTrace.h"

namespace radioBt {
static int lock=0;
struct Fixture { LinkTrace trace; };
static Fixture state;
static Fixture* rt=&state;
}
#define portENTER_CRITICAL(ptr) do { assert(++*(ptr)==1); } while(0)
#define portEXIT_CRITICAL(ptr) do { assert(--*(ptr)==0); } while(0)
static unsigned tick=0;
static unsigned millis(){return tick;}
#include "BtTraceBridge.h"
using namespace radioBt;

static unsigned forwarded=0;
static void called(){assert(!radioBt::lock);++forwarded;}
static AvCallback client=nullptr;
extern "C" void __real_BTA_AvEnable(uint16_t s,uint16_t f,AvCallback cb){
  assert(s==2 && f==3);client=cb;called();
}
extern "C" bool BTM_GetSecurityFlags(uint8_t*,uint8_t* out){*out=0x10;called();return true;}
extern "C" bool __real_btsnd_hcic_auth_request(uint16_t){called();return true;}
extern "C" bool __real_btsnd_hcic_disconnect(uint16_t,uint8_t){called();return true;}
extern "C" bool __real_btsnd_hcic_io_cap_req_reply(uint8_t*,uint8_t,uint8_t,uint8_t){called();return true;}
extern "C" uint8_t __real_btm_sec_l2cap_access_req(uint8_t*,uint16_t,uint16_t,bool,AwcSecCallback,void*){
  called();return 17;
}
extern "C" uint8_t __real_btm_sec_mx_access_request(uint8_t*,uint16_t,bool,uint32_t,uint32_t,AwcSecCallback,void*){
  called();return 1;
}
extern "C" void __real_btm_sec_connected(uint8_t*,uint16_t,uint8_t,uint8_t){called();}
extern "C" void __real_btm_sec_link_key_request(uint8_t*){called();}
extern "C" void __real_btm_sec_auth_complete(uint16_t,uint8_t){called();}
extern "C" void __real_btm_sec_encrypt_change(uint16_t,uint8_t,uint8_t){called();}
extern "C" void __real_btm_io_capabilities_rsp(uint8_t*){called();}
extern "C" void __real_btm_simple_pair_complete(uint8_t*){called();}
extern "C" void __real_btm_acl_disconnected(uint16_t,uint8_t){called();}
extern "C" void __real_l2c_csm_execute(void*,uint16_t,void*){called();}
extern "C" void __real_avdt_msg_send_cmd(void*,void*,uint8_t,void*){called();}
extern "C" void __real_avdt_ccb_ll_opened(void*,void*){called();}
extern "C" void __real_avdt_ccb_hdl_discover_rsp(void*,void*){called();}
extern "C" void __real_avdt_ccb_hdl_getcap_rsp(void*,void*){called();}
extern "C" void __real_avdt_scb_hdl_setconfig_rsp(void*,void*){called();}
extern "C" void __real_avdt_scb_hdl_setconfig_rej(void*,void*){called();}
extern "C" void __real_avdt_scb_hdl_open_rsp(void*,void*){called();}
extern "C" void __real_avdt_scb_hdl_open_rej(void*,void*){called();}
extern "C" void __real_avdt_scb_hdl_tc_open(void*,void*){called();}
static void callback(uint8_t event,void* data){assert(event==2 && data);called();}

static void pairing(Device d){
  Policy p;p.power(true);
  p.list.count=1;p.list.rows[0]=d;
  Menu menu;menu.open();menu.cursor=4;
  menu.input(p,false,false,true);
  menu.cursor=2;menu.input(p,false,false,true);
  assert(p.pairOnly==d.id && !p.checkPairKey(1) && !p.target.id.valid());
  p.choose(d,true);assert(!p.checkPairKey(-1));
  p.choose(d,true);assert(p.checkPairKey(0));
  assert(p.poll(0,true,true,false)==Op::Connect && !p.handoff(true,true));
  p.finishPair(true);
  assert(p.saved.last==d.id && p.dirty && !p.target.id.valid() && p.phase==Phase::Idle);
  Policy reboot;reboot.saved=p.saved;reboot.restore();
  assert(reboot.target.id==d.id && !reboot.pairOnly.valid() && reboot.checkPairKey(1));
  assert(reboot.poll(10,true,true,false)==Op::Connect);
  reboot.linked(11);assert(!reboot.handoff(true,false) && reboot.handoff(true,true));
  Device other;other.id.bytes[0]=9;
  p.choose(other,true);assert(p.poll(10,true,true,false)==Op::Connect);
  p.choose(d);assert(p.poll(11,true,true,false)==Op::Disconnect);
  p.finishPair(false);assert(p.target.id==d.id && !p.pairOnly.valid() && p.saved.count==1);
  p.choose(other,true);assert(p.poll(50,true,true,false)==Op::Connect);
  assert(p.poll(22050,true,true,false)==Op::Disconnect);
  p.finishPair(false);assert(!p.target.id.valid() && p.saved.count==1);
  p.list.rows[1]=other;p.list.count=2;
  p.forget(other.id);assert(p.poll(22500,true,true,false)==Op::Remove);
  p.removed(true);assert(p.saved.last==d.id);
  menu.open();menu.cursor=2;menu.input(p,false,false,true);
  menu.input(p,false,false,true);assert(menu.page==Menu::Timeline);
  menu.pages=2;menu.input(p,true,false,false);assert(menu.cursor==1);
  menu.input(p,false,false,true);assert(menu.page==Menu::Diagnostics && !menu.cursor);
}

int main(){
  Device d;d.id.bytes[0]=1;
  pairing(d);
  auto& t=rt->trace;
  t.begin(d.id,67,0xfffffff0u,false,0);
  tick=4;
  uint8_t other[6]={2};
  __wrap_btm_sec_connected(other,1,0,0);
  assert(!t.link(1) && t.count==2);
  auto id=d.id.bytes;
  __wrap_btm_sec_connected(id,4,0,0);
  assert(t.link(4) && t.rows[2].ms==20);
  assert(__wrap_btsnd_hcic_auth_request(4));
  __wrap_btm_sec_link_key_request(id);
  assert(!strcmp(t.rows[t.count-1].event,"Key available"));
  uint8_t peer[9]={0,0,0,0,0,1,1,0,5};
  __wrap_btm_io_capabilities_rsp(peer);
  assert(t.rows[t.count-1].code==5);
  __wrap_btm_sec_auth_complete(4,0);
  __wrap_btm_sec_encrypt_change(4,0,1);
  int ccb=0;
  assert(__wrap_btm_sec_l2cap_access_req(id,25,4,true,nullptr,&ccb)==17);
  uint16_t info[7]={0,0,0,0,0,3,0};
  __wrap_l2c_csm_execute(&ccb,13,info);
  assert(!strcmp(t.rows[t.count-1].event,"L2 security") && t.rows[t.count-1].code==3);
  const auto n=t.count;
  __wrap_l2c_csm_execute(&ccb,11,info);
  __wrap_l2c_csm_execute(&ccb,30,nullptr);
  assert(t.count==n);
  assert(__wrap_btm_sec_mx_access_request(id,25,true,0,0,nullptr,nullptr)==1);
  assert(t.rows[t.count-1].code==1);
  __wrap_avdt_ccb_ll_opened(id,nullptr);
  __wrap_avdt_msg_send_cmd(id,&ccb,3,nullptr);
  uint8_t code=41;
  __wrap_avdt_scb_hdl_setconfig_rej(&ccb,&code);
  assert(t.rows[t.count-1].code==41);
  __wrap_BTA_AvEnable(2,3,callback);
  uint8_t evt[9]={0,0,1,0,0,0,0,0,3};client(2,evt);
  assert(!strcmp(t.rows[t.count-1].event,"Stream fail"));
  assert(__wrap_btsnd_hcic_disconnect(4,19));
  __wrap_btm_acl_disconnected(4,22);
  assert(t.down && !t.link(4) && !strcmp(t.rows[t.count-1].event,"Local ended"));
  for(unsigned i=0;i<90;++i)t.add(i,"test",i);
  assert(t.count==56 && t.overflow && t.rows[55].code==89);
  Screen s;t.draw(s,7);assert(strstr(s.rows[6].value,"59"));
  t.begin(d.id,68,0,true,0);
  assert(!t.down && !t.overflow && !t.open && t.count==2);
  assert(!radioBt::lock && forwarded>=18);
  puts("PASS WG.04.8 dedicated bond, saved-key guard, cancellation, reconnect, security, L2CAP and AVDTP trace");
}
