#include <cassert>
#include <cstdio>
#include <cstring>
#include <initializer_list>
#include "BtDialogs.h"

using namespace radioBt;
using portMUX_TYPE=int;
#define portMUX_INITIALIZER_UNLOCKED 0
static int depth=0;
#define portENTER_CRITICAL(ptr) do{(void)(ptr);assert(!depth++);}while(0)
#define portEXIT_CRITICAL(ptr) do{(void)(ptr);assert(!--depth);}while(0)
static unsigned tick=0;
static unsigned millis(){return tick;}
static bool available=true;
static uint8_t card[2000]{};
static bool displayCacheReady(){return available;}
static size_t readDisplayCache(const char*,uint8_t* b,size_t size){
  assert(!depth && size==sizeof(card));memcpy(b,card,size);return size;
}
static bool writeDisplayRecord(const char*,unsigned at,const uint8_t* p,size_t size){
  assert(!depth && at+size<=sizeof(card));memcpy(card+at,p,size);return true;
}
#include "BtJournal.h"
namespace radioBt {
static portMUX_TYPE lock=0;
static PairGate pairingGate;
struct Signals {
  Address expected;
  LinkEvidence detail;
  bool closing=false,ended=false,authFailed=false,reasonPending=false,aclChanged=false;
};
static Signals sig;
}
static bool confirmed=false;
static unsigned confirms=0;
extern "C" void __real_BTA_DmConfirm(uint8_t*,bool yes){
  assert(!depth);confirmed=yes;++confirms;
}
static void (*sdpDone)(bool,void*)=nullptr;
extern "C" uint8_t __real_A2D_FindService(uint16_t,uint8_t*,void*,void(*cb)(bool,void*)){
  assert(!depth);
  if(sdpDone)return 1;
  sdpDone=cb;return 0;
}
#include "BtTrace.h"
extern "C" void __wrap_BTA_DmConfirm(uint8_t*,bool);
static unsigned returned=0;
static void done(bool,void*){++returned;}
using esp_bd_addr_t=uint8_t[6];
using esp_err_t=int;
static constexpr int ESP_OK=0;
static int esp_bt_gap_get_bond_device_num(){return 1;}
static int esp_bt_gap_get_bond_device_list(int*,esp_bd_addr_t* dest){
  memcpy(dest[0],sig.expected.bytes,6);return 0;
}
static int esp_bt_gap_ssp_confirm_reply(uint8_t* b,bool yes){
  __wrap_BTA_DmConfirm(b,yes);return 0;
}
static int esp_bt_gap_pin_reply(uint8_t*,bool,unsigned,uint8_t*){return 0;}
static int esp_bt_gap_ssp_passkey_reply(uint8_t*,bool,unsigned){return 0;}
enum class SetupItem { Bluetooth };
static SetupItem setupChoice;
static bool resumeNowPlaying=false,setupDetails=false,logoWorker=true;
static std::atomic<bool> setupPage{false},nowPlayingPage{true};
namespace volumeUi { constexpr unsigned hidden=0; }
static unsigned volumeNotice=0;
static void refreshSetup(){}
namespace radioBt {
struct Runtime {
  Editor editor;
  Policy policy;
  Menu menu;
  Journal log;
  bool changed=false,deferredEnd=false;
  unsigned screenId=0,pairTick=0,dialAt=0;
  std::atomic<unsigned> paintedPrompt{0};
  LinkTrace trace;
};
static Runtime state;
static Runtime* rt=&state;
bool visible(){return rt->menu.page!=Menu::Closed;}
#include "BtPairService.h"
}

#include "BtPairBridge.h"
static void confirmation(){
  Device receiver;receiver.id.bytes[0]=12;strcpy(receiver.name,"Car audio");
  auto& p=rt->policy;p.power(true);p.choose(receiver);
  assert(p.poll(10,true,true,false)==Op::Connect);
  sig.expected=receiver.id;
  assert(bonded(sig.expected)==1);
  pairingGate.begin(p.attempts);tick=100;
  Address other;other.bytes[0]=15;
  __wrap_BTA_DmConfirm(other.bytes,true);
  assert(!confirmed && confirms==1 && !pairingGate.pending.valid());
  assert(!challenge(other.bytes,Method::Compare,123));
  assert(challenge(sig.expected.bytes,Method::Compare,42));
  assert(!challenge(sig.expected.bytes,Method::Compare,43));
  servicePair(*rt,true);
  assert(setupPage && resumeNowPlaying && visible());
  assert(rt->editor.c.method==Method::Compare);
  Screen s;showPair(s,rt->editor,p.current);
  assert(strstr(s.rows[2].label,"000042") && s.selected==5);
  pairInput(false,false,true,false,false);
  assert(rt->editor.c.valid()); // screen not yet painted
  rt->paintedPrompt=s.prompt;
  pairInput(false,false,true,false,false);
  assert(rt->editor.c.valid()); // selection release
  pairInput(false,false,false,false,false);
  pairInput(false,true,false,false,false);
  pairInput(false,false,true,false,false);
  assert(rt->editor.c.valid()); // wait for highlighted accept
  rt->paintedPrompt=rt->editor.shown;
  pairInput(false,false,true,false,false);
  assert(confirmed && confirms==2 && !rt->editor.c.valid());
  __wrap_BTA_DmConfirm(sig.expected.bytes,true);
  assert(!confirmed && confirms==3);
  rt->menu.draw(p,s,tick,false,false);
  assert(!s.prompt && !strstr(s.rows[2].label,"000042"));
  pairingGate.begin(2);
  __wrap_BTA_DmConfirm(sig.expected.bytes,true);
  assert(!confirmed && confirms==3 && pairingGate.pending.method==Method::Consent);
  auto old=pairingGate.pending;
  assert(pairingGate.answer(old,false,tick));
  pairingGate.begin(3);
  __wrap_BTA_DmConfirm(sig.expected.bytes,true);
  auto selected=pairingGate.pending;
  assert(selected.method==Method::Consent && pairingGate.answer(selected,true,tick));
  __wrap_BTA_DmConfirm(sig.expected.bytes,true);
  assert(confirmed && confirms==4);
  pairingGate.begin(4);
  assert(!pairingGate.answer(old,true,tick));
  assert(challenge(sig.expected.bytes,Method::Compare,123456));
  tick+=25000;
  assert(!pairingGate.answer(pairingGate.pending,true,tick));
  assert(!pairingGate.consume(tick));
  pairingGate.close();
  sig.closing=true;
  assert(!challenge(sig.expected.bytes,Method::Pin));
  sig.closing=false;
  pairingGate.begin(p.attempts);
  assert(challenge(sig.expected.bytes,Method::Compare,654321));
  servicePair(*rt,true);rt->paintedPrompt=rt->editor.shown;
  pairInput(false,false,false,false,false);
  pairInput(false,false,true,false,false);
  assert(!confirmed && !p.desired() && rt->log.live.stage==Stage::Rejected);
}
static void editor(){
  for(auto method:{Method::Pin,Method::Pin16,Method::Enter,Method::Show}){
    Challenge q;q.id=1;q.method=method;q.since=0xfffffff0u;
    Editor e;e.start(q);
    assert(e.input(30,false,false,false,true)==Reply::No);
    assert(e.input(q.since+25000,false,false,false,false)==Reply::Expired);
    assert(e.input(30,false,false,true,false)==Reply::Wait);
    if(method==Method::Show){assert(!e.used);continue;}
    e.choice=10;e.input(32,false,false,true,false);assert(!e.used && !e.digits[0]);
    e.choice=11;assert(e.input(33,false,false,true,false)==Reply::Wait);
    const unsigned count=method==Method::Enter?6:16;
    for(unsigned j=0;j<count;++j){
      e.choice=j%10;
      assert(e.input(100+j,false,false,true,false)==Reply::Wait);
    }
    assert(e.full() && e.complete() && e.input(200,false,false,true,false)==Reply::Yes);
    if(method==Method::Enter)assert(e.passkey()==12345);
    e.clear();for(auto d:e.digits)assert(!d);
  }
}
static void services(){
  pairingGate.begin(5);
  assert(!__wrap_A2D_FindService(0x110b,sig.expected.bytes,nullptr,done));
  assert(pairingGate.search==Search::Looking);
  assert(__wrap_A2D_FindService(0x110b,sig.expected.bytes,nullptr,done)==1);
  auto cb=sdpDone;sdpDone=nullptr;cb(true,nullptr);
  assert(returned==1 && pairingGate.search==Search::Found);
  assert(!__wrap_A2D_FindService(0x110b,sig.expected.bytes,nullptr,done));
  pairingGate.begin(6);sdpDone(false,nullptr);
  assert(returned==2 && pairingGate.search==Search::Unknown);
}
static void records(){
  Journal j;
  available=false;
  for(unsigned i=1;i<=25;++i){j.live.n=i;j.enqueue();}
  j.service(tick,true);assert(j.failed);
  available=true;tick+=3001;j.service(tick,true);
  for(unsigned i=0;i<20;++i){tick+=501;j.service(tick,false);}
  assert(!j.dirty && j.disk.read(19)->n==6 && j.disk.read(0)->n==25);
  j.live.reason=21;j.enqueue();tick+=501;j.service(tick,false);
  Journal reboot;reboot.service(tick,true);
  assert(reboot.disk.last==20 && reboot.disk.read(0)->reason==21);
  reboot.live.n=1;reboot.enqueue();tick+=501;reboot.service(tick,false);
  assert(reboot.disk.last==21 && reboot.disk.read(19)->n==7);
  card[1]^=1;
  Journal corrupt;corrupt.service(tick,true);assert(corrupt.disk.last==20);
  auto& p=rt->policy;
  auto& a=rt->log.live;a=Attempt{};a.n=1;
  p.phase=Phase::Dialing;sig.detail.acceptAcl(4,tick);
  observeAttempt(*rt,sig,Method::None,Search::Failed,tick);
  Screen s;diagnosticsPage(s,&a);
  assert(strstr(s.rows[2].label,"0x04") && strstr(s.rows[5].label,"Failed"));
  Menu m;m.open();m.cursor=2;m.input(p,false,false,true);
  assert(m.page==Menu::Diagnostics);
  m.input(p,true,false,false);assert(m.cursor==20);
  m.input(p,false,false,true);assert(m.page==Menu::Devices);
}
int main(){
  confirmation();editor();services();records();
  puts("PASS WG.04.7 consent, SSP, PIN, timeout, SDP forwarding, history rotation and reboot");
}
