#pragma once
// Implementation included once by main.cpp after the .56 PCM/media hooks.
// The decoder loop owns policy, NVS and output changes. BtAppT and BTC
// publish bounded events only. No new persistent task or audio buffer.
#include "BtDialogs.h"
#include "BtJournal.h"
#include "BtTrace.h"
#include <esp_gap_bt_api.h>
#include <esp_bt_main.h>
#include <esp_wifi.h>

namespace radioBt {
static_assert(ESP_BT_STATUS_RMT_DEV_DOWN==10,"review SDK status mapping");
static int powerMode(){
  wifi_ps_type_t mode;
  return esp_wifi_get_ps(&mode)==ESP_OK?int(mode):-1;
}
static unsigned pendingBt(){
  portENTER_CRITICAL(&audio_tools::awc_pcm_mux);
  const unsigned count=audio_tools::awc_pcm.underruns;
  portEXIT_CRITICAL(&audio_tools::awc_pcm_mux);
  return count;
}
struct Signals {
  Address expected,removing,peer;
  LinkEvidence detail;
  bool reasonPending=false,aclPending=false,aclChanged=false;
  uint16_t handle=0xffff;
  bool pairingOnly=false,closing=false,linked=false,ended=false,authFailed=false;
  int removed=0;
  Device named;
};
struct Event {
  const char* reason=nullptr;
  LinkEvidence detail;
  char target[64]{};
  unsigned startFill=0,lowFill=0,endFill=0,rx=0,rate=0,span=0,held=0,pausedRx=0,recovery=0;
  bool pageEvent=false,terminal=false,manual=false,refillPending=false;
  const char* decision=nullptr;
  const char* termination=nullptr;
  unsigned slack=0,debt=0;
  int ack=-1,seenAge=-1,downAge=-1,sequence=-1;
  unsigned lead=0,extra=0,backoff=0,remaining=0;
  unsigned consume=0,budget=0,floor=0,tryIndex=0;
  int ps0=-1,ps1=-1,ps2=-1;
  int profileMs=-1,mediaMs=-1;
  unsigned btUnder=0,spUnder=0;
  unsigned attempt=0,elapsed=0,aclMs=0,retry=0;
  unsigned heap=0,block=0,low=0,ps=0,ms=0;
};
struct Runtime {
  Policy policy;
  Editor editor;
  Journal log;
  std::atomic<unsigned> paintedPrompt{0};
  unsigned screenId=0,pairTick=0;
  bool inspectBond=false;
  LinkTrace trace,snapshot;
  bool dedicated=false;
  int8_t beforeBond=-1;
  Address checkedPeer;
  PageWindow page;
  PageReserve reserve;
  AclFence teardown;
  RetryOpportunity retryGate;
  PageCounts counts[2];
  Address preparingPeer;
  unsigned preparingId=0,lastDown=0,seenAt[maxSaved+maxResults]{};
  unsigned firstDue=0,lastBackoff=0,prepareRx=0;
  bool firstPending=false;
  bool manual=false;
  unsigned tryIndex=0,recoveryAttempt=0;
  Device dialing;
  unsigned reportedBt=0,reportedSpeaker=0,btBase=0,spBase=0;
  int beforePs=-1,duringPs=-1,afterPs=-1;
  bool drain=false,deferredEnd=false,waitingAcl=false;
  bool intentional=false,speakerChosen=false;
  Address lostPeer;
  unsigned lostAt=0,heldAt=0,rxAt=0;
  bool recovering=false;
  radioHealth::Telemetry telemetry;
  Menu menu;
  Screen front,copy,previous;
  std::atomic_flag gate=ATOMIC_FLAG_INIT;
  std::atomic<bool> shown{false},profile{false},accepting{false};
  std::atomic<int> startup{0};
  std::atomic<unsigned> write{0},read{0},overflow{0};
  Finding found[20]{};
  std::atomic<bool> stopped{false};
  bool changed=true,initialized=false,storageError=false,readName=false;
  uint32_t opened=0,published=0,initAfter=0;
  unsigned errors=0,coex=0,initStack=0,wifiInterruptions=0;
  uint32_t lastCheck=0;
  bool room=true;
  Event history[12];
  uint32_t dialAt=0;
  bool mediaReady=false;
  LinkEvidence latest;
  unsigned head=0,tail=0;
  void record(const char* why){
    radioHealth::mark(radioHealth::Bluetooth);
    auto& e=history[head++%12];
    const auto caps=MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT;
    e.reason=why;e.ms=millis();
    e.decision=nullptr;e.termination=nullptr;e.sequence=-1;
    e.pageEvent=e.terminal=false;e.manual=manual;e.tryIndex=tryIndex;
    e.consume=reserve.rate;e.budget=reserve.budget;e.floor=reserve.floor;
    e.recovery=recovering?e.ms-lostAt:0;
    label(e.target,dialing);
    e.attempt=policy.attempts;e.detail=latest;
    e.ps0=beforePs;e.ps1=duringPs;e.ps2=afterPs;
    e.profileMs=latest.sawLink?int(latest.linkedAt-dialAt):-1;
    e.mediaMs=latest.sawMedia?int(latest.startedAt-dialAt):-1;
    e.btUnder=reportedBt+pendingBt()-btBase;
    e.spUnder=reportedSpeaker+speakerPcm.pendingUnderruns()-spBase;
    e.elapsed=e.attempt?e.ms-dialAt:0;
    e.aclMs=latest.acl>=0?latest.aclAt-dialAt:0;
    e.retry=policy.waiting && int32_t(policy.retryAt-e.ms)>0?policy.retryAt-e.ms:0;
    e.heap=heap_caps_get_free_size(caps);
    e.block=heap_caps_get_largest_free_block(caps);
    e.low=heap_caps_get_minimum_free_size(caps);
    e.ps=heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
    if(head-tail>12)++tail;
    changed=true;
  }
  void finishPriority(const char* cause){
    radioHealth::releasePage();
    afterPs=powerMode();
    pageEvent(cause);
  }
  void pageEvent(const char* why){
    record(why);
    auto& e=history[(head-1)%12];
    e.pageEvent=true;e.startFill=page.before;e.lowFill=page.lowest;e.endFill=page.after;
    e.rx=page.bytes;e.rate=page.baseRate;e.span=page.elapsed;
    e.pausedRx=radioHealth::pausedBytes.load()-rxAt;
    e.held=radioHealth::pauseMs.load()-heldAt;
  }
};
static Runtime* rt=nullptr;
static portMUX_TYPE lock=portMUX_INITIALIZER_UNLOCKED;
static Signals sig;
static PairGate pairingGate;
static std::atomic<bool> online{false};
bool connected(){return online.load();}
bool enabled(){return rt && rt->shown.load();}
bool visible(){return rt && rt->menu.page!=Menu::Closed;}
bool open(){if(!rt)return false;rt->menu.open();rt->changed=true;return true;}
void input(bool a,bool c,bool b,bool leave){
  if(!rt)return;
  if(leave)rt->menu.leave(rt->policy);
  else rt->menu.input(rt->policy,a,c,b);
  rt->changed=true;
}
void disable(){if(rt){rt->policy.power(false);rt->changed=true;}}
void init(){
  if(rt)return;
  auto* mem=radioWifi::external(sizeof(Runtime));
  if(!mem)return;
  rt=new(mem) Runtime{};
  auto& p=rt->policy;
  Preferences n;
  if(n.begin("awc-bt",true)){
    if(n.getBytesLength("devices")!=sizeof(Store) ||
       n.getBytes("devices",&p.saved,sizeof(Store))!=sizeof(Store) || !p.saved.valid()){
      p.saved=Store{};p.notice="Saved data invalid";
    }
    n.end();
  }else if(n.begin("connected_bda",true)){
    // Read-only .56 migration. Never infer a name, power on, or modify
    // the old namespace. A successful connection can supply its real name.
    Device d;
    if(n.getBytesLength("src_bda")==6 && n.getBytes("src_bda",d.id.bytes,6)==6 && d.id.valid())
      p.saved.remember(d);
    n.end();
  }
  p.restore();rt->shown=p.saved.enabled!=0;
}
static void save(){
  auto& p=rt->policy;
  if(!p.dirty)return;
  Preferences n;
  bool ok=n.begin("awc-bt",false);
  if(ok){ok=n.putBytes("devices",&p.saved,sizeof(Store))==sizeof(Store);n.end();}
  p.dirty=false;
  rt->storageError=!ok;
  rt->changed=true;
}
Screen& painted(){return rt->previous;}
const Screen* screen(){
  if(!rt)return nullptr;
  if(!rt->gate.test_and_set(std::memory_order_acquire)){
    rt->copy=rt->front;
    rt->gate.clear(std::memory_order_release);
  }
  auto& s=rt->copy;
  if(s.details){
    if(s.history)diagnosticsPage(s,rt->log.disk.read(s.history-1));
    if(rt->log.failed)copyText(s.status,sizeof(s.status),"SD error");
    else if(rt->log.dirty)copyText(s.status,sizeof(s.status),"Pending");
    else copyText(s.status,sizeof(s.status),rt->log.loaded?"SD ready":"SD idle");
  }
  return &rt->copy;
}
static void publish(uint32_t now,bool live){
  auto& r=*rt;
  if(!r.changed && now-r.published<500)return;
  if(r.gate.test_and_set(std::memory_order_acquire))return;
  r.menu.draw(r.policy,r.front,now,live,r.startup==1);
  if(r.editor.c.valid())showPair(r.front,r.editor,r.policy.current);
  else if(r.front.timeline){
    portENTER_CRITICAL(&lock);
    r.snapshot=r.trace;
    portEXIT_CRITICAL(&lock);
    r.menu.pages=r.snapshot.count?(r.snapshot.count+6)/7:1;
    r.snapshot.draw(r.front,r.menu.cursor);
  }
  else if(r.front.details)diagnosticsPage(r.front,&r.log.live);
  else if(r.storageError)copyText(r.front.heading,sizeof(r.front.heading),"NVS save failed");
  r.gate.clear(std::memory_order_release);
  r.published=now;r.changed=false;
}
void rendered(unsigned id){if(rt)rt->paintedPrompt.store(id);}
bool pairing(){return rt && rt->editor.c.valid();}
void serviceLog(){
  if(!rt || radioHealth::paging.load() || radioHealth::negotiating.load() ||
     wifiHold.load() || wifiLost.load() || boundary.load() || stationBoundary.load())return;
  auto& log=rt->log;
  const unsigned now=millis();
  if((!log.dirty && (!rt->copy.details || log.loaded)) || (log.next && int32_t(now-log.next)<0))return;
  if(netWanted.load() && (!log.audioGood.load() || now-log.audioGood.load()>300 || netFill()<24576))return;
  const auto caps=MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT;
  if(heap_caps_get_free_size(caps)<16384 || heap_caps_get_largest_free_block(caps)<4096){log.next=now+500;return;}
  log.service(now,rt->copy.details);
}
static void inquiry(esp_bt_gap_cb_param_t* data){
  if(!rt->accepting.load())return;
  const auto& result=data->disc_res;
  const unsigned n=rt->write.load();
  if(n-rt->read.load()>=20){++rt->overflow;return;}
  auto& f=rt->found[n%20];f=Finding{};
  f.device.id=address(result.bda);
  for(int i=0;i<result.num_prop;++i){
    const auto& p=result.prop[i];
    if(!p.val || p.len<=0)continue;
    auto bytes=static_cast<const uint8_t*>(p.val);
    if(p.type==ESP_BT_GAP_DEV_PROP_COD && p.len>=4){
      uint32_t c;memcpy(&c,bytes,sizeof(c));f.cod(c);
    }else if(p.type==ESP_BT_GAP_DEV_PROP_BDNAME)f.device.rename(bytes,p.len);
    else if(p.type==ESP_BT_GAP_DEV_PROP_EIR)f.eir(bytes,p.len);
  }
  rt->write.store(n+1);
}
static void nameFromPeer(const uint8_t* bda,const uint8_t* text,size_t size,bool success){
  Device d;d.id=address(bda);
  if(success)d.rename(text,size);
  portENTER_CRITICAL(&lock);
  if(sig.expected==d.id && !sig.closing){
    if(!success)sig.authFailed=true;
    else if(*d.name)sig.named=d;
  }
  portEXIT_CRITICAL(&lock);
}
} // namespace radioBt

#include "BtPairBridge.h"
#include "BtTraceBridge.h"
// BTC records requests. Only a fresh user decision can authorize the peer.
bool awcGap(esp_bt_gap_cb_event_t event,esp_bt_gap_cb_param_t* data){
  using namespace radioBt;
  switch(event){
    case ESP_BT_GAP_ACL_CONN_CMPL_STAT_EVT:{
      const auto& c=data->acl_conn_cmpl_stat;
      const uint32_t tick=millis();
      portENTER_CRITICAL(&radioBt::lock);
      if(sig.aclPending && sig.peer==address(c.bda) && sig.peer.valid() &&
         sig.detail.acceptAcl(hci(unsigned(c.stat)),tick)){
        radioHealth::releasePage();
        sig.aclPending=false;sig.aclChanged=true;
        sig.handle=sig.detail.acl==0?c.handle:0xffff;
      }
      portEXIT_CRITICAL(&radioBt::lock);
      return true;
    }
    case ESP_BT_GAP_ACL_DISCONN_CMPL_STAT_EVT:{
      const auto& c=data->acl_disconn_cmpl_stat;
      portENTER_CRITICAL(&radioBt::lock);
      if(sig.peer==address(c.bda) && sig.peer.valid() && sig.handle==c.handle){
        sig.detail.reason=hci(unsigned(c.reason));sig.reasonPending=true;
        pairingGate.close();
      }
      portEXIT_CRITICAL(&radioBt::lock);
      return true;
    }
    case ESP_BT_GAP_DISC_RES_EVT:inquiry(data);return true;
    case ESP_BT_GAP_DISC_STATE_CHANGED_EVT:
      if(data->disc_st_chg.state==ESP_BT_GAP_DISCOVERY_STOPPED){
        rt->accepting=false;rt->stopped=true;
      }
      return true;
    case ESP_BT_GAP_PIN_REQ_EVT:{
      auto& pin=data->pin_req;
      if(!challenge(pin.bda,pin.min_16_digit?Method::Pin16:Method::Pin)){
        esp_bt_pin_code_t empty={};
        esp_bt_gap_pin_reply(pin.bda,false,0,empty);
      }
      return true;
    }
    case ESP_BT_GAP_CFM_REQ_EVT:
      if(!challenge(data->cfm_req.bda,Method::Compare,data->cfm_req.num_val))
        esp_bt_gap_ssp_confirm_reply(data->cfm_req.bda,false);
      return true;
    case ESP_BT_GAP_KEY_REQ_EVT:
      if(!challenge(data->key_req.bda,Method::Enter))
        esp_bt_gap_ssp_passkey_reply(data->key_req.bda,false,0);
      return true;
    case ESP_BT_GAP_KEY_NOTIF_EVT:
      if(!challenge(data->key_notif.bda,Method::Show,data->key_notif.passkey))
        esp_a2d_source_disconnect(data->key_notif.bda);
      return true;
    case ESP_BT_GAP_AUTH_CMPL_EVT:
      portENTER_CRITICAL(&radioBt::lock);
      if(sig.peer.valid() && sig.peer==address(data->auth_cmpl.bda)){
        sig.detail.auth=int(data->auth_cmpl.stat);
        rt->trace.add(millis(),"GAP auth",sig.detail.auth);
        pairingGate.close();
      }
      portEXIT_CRITICAL(&radioBt::lock);
      // Remote power loss is transient. Keep the saved reconnect target.
      if(data->auth_cmpl.stat==ESP_BT_STATUS_RMT_DEV_DOWN)return true;
      nameFromPeer(data->auth_cmpl.bda,data->auth_cmpl.device_name,sizeof(data->auth_cmpl.device_name),
                   data->auth_cmpl.stat==ESP_BT_STATUS_SUCCESS);
      return true;
    case ESP_BT_GAP_READ_REMOTE_NAME_EVT:
      if(data->read_rmt_name.stat==ESP_BT_STATUS_SUCCESS)
        nameFromPeer(data->read_rmt_name.bda,data->read_rmt_name.rmt_name,sizeof(data->read_rmt_name.rmt_name),true);
      return true;
    case ESP_BT_GAP_REMOVE_BOND_DEV_COMPLETE_EVT:
      portENTER_CRITICAL(&radioBt::lock);
      if(sig.removing==address(data->remove_bond_dev_cmpl.bda))
        sig.removed=data->remove_bond_dev_cmpl.status==ESP_BT_STATUS_SUCCESS?1:-1;
      portEXIT_CRITICAL(&radioBt::lock);
      return true;
    default:return false;
  }
}

// Serialize user callbacks on BtAppT with the existing connection-generation gate.
bool awcLink(uint16_t event,esp_a2d_cb_param_t* data){
  using namespace radioBt;
  if(event==ESP_A2D_PROF_STATE_EVT){
    rt->profile=data->a2d_prof_stat.init_state==ESP_A2D_INIT_SUCCESS;
    return false;
  }
  if(event==ESP_A2D_AUDIO_STATE_EVT){
    const auto id=address(data->audio_stat.remote_bda);
    const uint32_t now=millis();
    portENTER_CRITICAL(&radioBt::lock);
    const bool ok=id.valid() && sig.expected==id && !sig.closing && sig.linked;
    if(ok && data->audio_stat.state==ESP_A2D_AUDIO_STATE_STARTED){
      if(!sig.detail.sawMedia)rt->trace.add(now,"Media started");
      sig.detail.started(now);
    }
    portEXIT_CRITICAL(&radioBt::lock);
    return ok;
  }
  if(event!=ESP_A2D_CONNECTION_STATE_EVT)return true;
  const auto id=address(data->conn_stat.remote_bda);
  const auto state=data->conn_stat.state;
  const uint32_t now=millis();
  portENTER_CRITICAL(&radioBt::lock);
  const bool ours=sig.expected==id && id.valid() && !sig.pairingOnly;
  if(sig.peer==id && id.valid())rt->trace.add(now,"A2DP state",int(state));
  const bool accept=ours && (!sig.closing || state==ESP_A2D_CONNECTION_STATE_DISCONNECTED);
  if(accept && sig.linked && (state==ESP_A2D_CONNECTION_STATE_CONNECTED ||
                             state==ESP_A2D_CONNECTION_STATE_CONNECTING)){
    portEXIT_CRITICAL(&radioBt::lock);
    return false; // A duplicate must not invalidate a live media generation.
  }
  if(ours && state==ESP_A2D_CONNECTION_STATE_DISCONNECTED){
    radioHealth::releasePage();
    sig.detail.disc=int(data->conn_stat.disc_rsn);
    sig.ended=true;sig.expected={};sig.linked=false;pairingGate.close();
  }else if(accept && state==ESP_A2D_CONNECTION_STATE_CONNECTED){
    sig.detail.connected(now);
    sig.linked=true;
    radioHealth::releasePage();
  }
  portEXIT_CRITICAL(&radioBt::lock);
  if(!accept && state==ESP_A2D_CONNECTION_STATE_CONNECTED){
    tracePeer(data->conn_stat.remote_bda,"App stale close");
    esp_a2d_source_disconnect(data->conn_stat.remote_bda);
  }
  return accept;
}

namespace radioBt {
static void launch(void*){
  auto cfg=a2dpPtr->defaultConfig(TX_MODE);
  cfg.name="AWC Core2";
  cfg.wait_for_connection=false;
  cfg.auto_reconnect=false;
  cfg.tx_write_timeout_ms=1000;
  cfg.delay_ms=0;
  // Arduino 2.0.17 btStart spins in IDLE on a failed controller init.
  // Check the identical default controller config before it gets there.
  esp_bt_controller_config_t controller=BT_CONTROLLER_INIT_CONFIG_DEFAULT();
  wifi_ps_type_t power=WIFI_PS_MIN_MODEM;
  bool ok=esp_wifi_get_ps(&power)==ESP_OK && power!=WIFI_PS_NONE &&
          esp_bt_controller_get_status()==ESP_BT_CONTROLLER_STATUS_IDLE &&
          esp_bt_controller_init(&controller)==ESP_OK &&
          esp_bt_controller_get_status()==ESP_BT_CONTROLLER_STATUS_INITED;
  if(ok){
    audio_tools::awc_a2dp_connection_observer=onA2dpConnectionState;
    a2dpPtr->source().set_ssp_enabled(true);
    a2dpPtr->source().set_on_audio_state_changed(onA2dpAudioState,nullptr);
    ok=a2dpPtr->begin(cfg) && esp_bluedroid_get_status()==ESP_BLUEDROID_STATUS_ENABLED;
  }
  rt->initStack=unsigned(uxTaskGetStackHighWaterMark(nullptr));
  rt->startup.store(ok?2:-1);
  vTaskDelete(nullptr);
}
static void start(uint32_t now,bool allow){
  auto& r=*rt;
  auto& p=r.policy;
  if(!r.startup && (p.saved.enabled || p.erase.valid()) && allow &&
     (!r.initAfter || int32_t(now-r.initAfter)>=0)){
    r.initAfter=now+5000;
    wifi_ps_type_t ps=WIFI_PS_MIN_MODEM;
    if(esp_wifi_get_ps(&ps)!=ESP_OK || ps==WIFI_PS_NONE){
      ++r.coex;p.notice="Wi-Fi sleep required";r.changed=true;return;
    }
    const auto caps=MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT;
    if(heap_caps_get_free_size(caps)<56*1024 || heap_caps_get_largest_free_block(caps)<20*1024){
      p.notice="Low memory";r.changed=true;return;
    }
    r.record("init-before");
    r.startup=1;r.opened=now;
    if(xTaskCreatePinnedToCore(launch,"awc-bt-init",4096,nullptr,1,nullptr,1)!=pdPASS)
      r.startup=-1;
  }
  if(!r.initialized && r.startup==2 && r.profile){
    r.initialized=true;bluetoothStarted=true;
    r.record("init-after");
  }
  if(!r.initialized && r.startup && (r.startup<0 || now-r.opened>=15000)){
    if(r.startup!=-2){r.startup=-2;r.record("init-failed");++r.errors;}
    p.notice="Bluetooth unavailable";
    p.pendingScan=false;
  }
}
static void removeBond(Policy& p){
  esp_bd_addr_t bonds[16];
  int count=esp_bt_gap_get_bond_device_num();
  if(count<0 || count>16 || (count && esp_bt_gap_get_bond_device_list(&count,bonds)!=ESP_OK)){
    p.removed(false);return;
  }
  for(int i=0;i<count;++i)if(address(bonds[i])==p.erase){
    portENTER_CRITICAL(&lock);
    sig.removing=p.erase;sig.removed=0;
    portEXIT_CRITICAL(&lock);
    if(esp_bt_gap_remove_bond_device(bonds[i])!=ESP_OK)p.removed(false);
    return;
  }
  p.removed(true); // record can outlive a bond erased by the stack
}
#include "BtPairService.h"
static void advance(Policy& p,uint32_t now){
  auto& r=*rt;
  for(unsigned i=0;i<20 && r.read.load()!=r.write.load();++i){
    const unsigned n=r.read.load();
    if(p.phase==Phase::Searching && p.list.add(r.found[n%20],p.saved.count)){
      r.changed=true;
      const int i=p.list.find(r.found[n%20].device.id);
      if(i>=0)r.seenAt[i]=now;
    }
    r.read=n+1;
  }
  if(r.stopped.exchange(false) && p.scanning()){p.stopped();r.record("scan-done");}
  Signals e;
  portENTER_CRITICAL(&lock);
  const auto method=pairingGate.observed;
  const auto search=pairingGate.search;
  e=sig;sig.reasonPending=sig.aclChanged=false;sig.ended=sig.authFailed=false;sig.named={};sig.removed=0;
  portEXIT_CRITICAL(&lock);
  r.latest=e.detail;
  e.ended=e.ended || r.deferredEnd;
  r.drain=PageWindow::draining(now,r.dialAt,e.aclPending && !e.detail.sawLink &&
                              (e.ended || p.phase==Phase::Idle));
  // Do not replace a known ACL handle while the previous transport
  // is still closing. A GAP disconnect can precede A2DP or follow it.
  const bool wasClosingAcl=r.teardown.pending;
  const bool closingAcl=r.teardown.wait(now,e.ended || (e.aclChanged && !e.expected.valid()),
                                         e.handle!=0xffff,e.detail.reason>=0);
  if(closingAcl)r.drain=true;
  if(wasClosingAcl!=closingAcl)r.record(closingAcl?"acl-drain":
    e.detail.reason>=0?"acl-released":"acl-guard-expired");
  // If profile-down won the race, wait for GAP before deciding whether a
  // manual page timeout is retryable. Never wait past the original guard.
  r.deferredEnd=e.ended && r.drain && e.aclPending && p.phase==Phase::Dialing && p.manual &&
                p.desired() && !e.authFailed;
  if(!r.dedicated && e.detail.auth>=0 && r.log.live.auth!=e.detail.auth)
    r.log.live.bonded=bonded(e.peer);
  observeAttempt(r,e,method,search,now);
  if(e.aclChanged && !r.page.active)r.record("acl-late");
  if(e.reasonPending)r.lastDown=now;
  if(e.reasonPending && !e.ended){
    r.record("acl-down");
    r.history[(r.head-1)%12].termination=e.detail.termination(r.intentional || (p.phase!=Phase::Idle && !p.desired()),
        r.speakerChosen || !p.saved.enabled);
  }
  if(e.removed){p.removed(e.removed>0);r.record(e.removed>0?"forgot":"forget-failed");}
  if(e.named.id.valid() && e.named.id==p.current.id){
    p.current=e.named;
    if(p.target.id==e.named.id)p.target=e.named;
    const int i=p.list.find(e.named.id);
    if(i>=0)p.list.rows[i]=e.named;
    if(p.active())p.dirty=p.saved.remember(e.named) || p.dirty;
    awcStatusName(e.named.id.bytes,e.named.name);r.changed=true;
  }
  // The dedicated procedure has no outgoing audio profile and thus no
  // A2DP DISCONNECTED to wait for. GAP auth is delivered after key storage.
  if(r.dedicated){
    const bool closing=p.phase==Phase::Closing;
    const bool complete=e.detail.auth>=0 || e.detail.acl>0;
    if(!complete && !(closing && (e.detail.reason>=0 || now-p.since>=PageWindow::Limit)))return;
    auto& a=r.log.live;
    a.bonded=bonded(p.current.id);
    const bool success=!closing && p.desired() && e.detail.auth==0 && a.bonded==1;
    if(!closing && !refused(a.stage))
      a.stage=!p.desired()?Stage::Cancelled:success?Stage::Bonded:Stage::AuthError;
    portENTER_CRITICAL(&lock);
    sig.expected={};sig.closing=true;pairingGate.close();
    r.trace.add(millis(),success?"Bond saved":closing?"Pair stopped":"Pair failed");
    portEXIT_CRITICAL(&lock);
    radioHealth::releasePage();
    r.drain=r.teardown.wait(now,true,e.handle!=0xffff,e.detail.reason>=0) ||
            PageWindow::draining(now,r.dialAt,e.aclPending);
    r.deferredEnd=false;r.dedicated=false;
    p.finishPair(success);
    r.log.enqueue();r.record(success?"bond-saved":"bond-ended");
    return;
  }
  if(e.authFailed && p.phase==Phase::Dialing && p.desired()){
    p.failure(now,"Pairing failed");p.target={};r.record("auth-failed");
    r.history[(r.head-1)%12].terminal=r.counts[r.manual].finish(false,false);
  }
  if(e.ended){
    if(r.deferredEnd)return;
    const bool closing=p.phase==Phase::Closing || (!p.desired() && !e.authFailed);
    const char* why=e.detail.outcome(closing,p.timedOut,p.phase==Phase::Linked);
    if(p.phase==Phase::Linked && p.desired()){r.lostAt=now;r.recovering=true;r.lostPeer=p.current.id;}
    r.intentional=closing && !p.timedOut;r.speakerChosen=r.intentional && !p.saved.enabled;
    const bool hadLink=e.detail.sawLink || p.phase==Phase::Linked;
    const bool terminal=r.counts[r.manual].finish(false,r.intentional && !e.authFailed);
    p.gone(now,e.detail.acl,esp_random());
    r.lastBackoff=p.waiting?p.retryAt-now:0;
    r.record(why);
    r.history[(r.head-1)%12].terminal=terminal;
    if(hadLink || r.intentional)
      r.history[(r.head-1)%12].termination=e.detail.termination(r.intentional,r.speakerChosen);
  }
  else if(e.linked && p.phase==Phase::Dialing && p.desired()){
    p.linked(now);r.inspectBond=true;
    awcStatusName(p.current.id.bytes,p.current.name);
    r.readName=true;r.record("connected");
  }
}
static const char* streamBlock(const PageReserve& reserve,unsigned session,unsigned revision){
  if(boundary.load() || stationBoundary.load() || (reserve.sampling && revision!=reserve.revision) ||
     (netOnline.load() && streamStation.load()!=requestedStation.load()))return "station_transition";
  if(!netOnline.load() || !netWanted.load() || parked || wifiHold.load() ||
     wifiLost.load() || !session)return "stream_offline";
  if(stationPcmPaused || recoveryPrefill || refill.holding)return "prefill";
  if(!reserve.sampling || reserve.session!=session)return "session_change";
  return nullptr;
}

// Keep Policy idle until the worker confirms this request. The decoder can
// continue producing speaker PCM, cancelling or switching stations meanwhile.
static bool prepareDial(Runtime& r,unsigned now,bool candidate,bool streaming){
  auto& p=r.policy;
  auto& reserve=r.reserve;
  const unsigned session=radioRx.session.load(),revision=stationRevision.load();
  const bool valid=streaming && !wifiHold.load() && !wifiLost.load() && !refill.holding &&
                   streamStation.load()==requestedStation.load();
  const bool same=valid && reserve.session==session && reserve.revision==revision;
  const bool obsolete=r.preparingId && (!candidate || !same || p.target.id!=r.preparingPeer);
  if(reserve.armed){
    const unsigned token=radioHealth::quiet.load();
    if(token && (obsolete || !same || !streaming || !netWanted.load() || wifiMenu->visible() ||
       !PageReserve::hold(now-radioHealth::pageStart.load(),radioHealth::pageBudget.load(),
                          netFill(),radioHealth::pageFloor.load())))
      radioHealth::stopQuiet(token);
    if(!radioHealth::quiet.load()){
      const auto gate=radioHealth::snapshotGate();
      if(gate.acked && same){
        reserve.resume(gate.stopped,gate.head,gate.tail);
        r.recoveryAttempt=gate.attempt;
      }else reserve.cancelUnused();
    }
  }
  if(!reserve.armed)reserve.sample(millis(),session,revision,valid,nh.load(),nt.load());
  if(obsolete){
    radioHealth::releasePage();r.preparingId=0;r.retryGate.reset();
    r.page.preparing=r.firstPending=false;
    return candidate; // re-evaluate a replacement on the next decoder iteration
  }
  if(!candidate){
    r.page.preparing=r.firstPending=false;
    if(!p.waiting)r.retryGate.reset();
    return false;
  }
  const unsigned fill=netFill();
  const char* blocked=streamBlock(reserve,session,revision);
  if(r.preparingId){
    const auto gate=radioHealth::snapshotGate();
    const auto step=gate.inspect(millis(),reserve.budget,fill,reserve.floor);
    if(!blocked && step==PageGate::Step::Wait)return true;
    if(blocked || step==PageGate::Step::Live){
      radioHealth::stopQuiet(r.preparingId);
      reserve.reject(blocked?blocked:!gate.acked?"ack_timeout":"prep_guard");
    }
    return false;
  }
  if(!r.firstPending && (!p.waiting || !r.counts[p.manual].sequenceActive)){r.firstDue=now;r.firstPending=true;}
  const unsigned latency=radioRx.late.load()+(radioRx.poll.load()+999)/1000+
                         (radioRx.readUs.load()+999)/1000;
  now=millis();
  if(p.waiting && r.retryGate.defer(reserve,now,p.retryAt,fill,latency,blocked))return true;
  const unsigned budget=reserve.plan(now,fill,latency,blocked);
  // Keep the original bounded first-dial opportunity when the estimate
  // is unavailable or still building. Never wait for 160 KiB if ready.
  if(!budget)return r.page.wait(now,!p.waiting,streaming,fill);
  r.page.preparing=false;
  r.preparingPeer=p.target.id;
  r.prepareRx=radioHealth::rxBytes.load();
  r.rxAt=radioHealth::pausedBytes.load();
  r.heldAt=radioHealth::pauseMs.load();
  radioHealth::pageStart=now;
  radioHealth::pageSession=session;
  radioHealth::pageRevision=revision;
  radioHealth::pageBudget=budget;
  radioHealth::pageFloor=reserve.floor;
  radioHealth::paging=true;
  r.preparingId=radioHealth::requestQuiet(now,reserve.rate);
  return true;
}

static void perform(Policy& p,Op op,uint32_t now){
  auto& r=*rt;
  switch(op){
    case Op::Scan:
      memset(r.seenAt,0,sizeof(r.seenAt));
      r.stopped=false;r.accepting=true;r.record("scan");
      if(esp_bt_gap_start_discovery(ESP_BT_INQ_MODE_GENERAL_INQUIRY,6,0)!=ESP_OK){
        r.accepting=false;p.stopped();p.notice="Scan failed";++r.errors;
      }
      break;
    case Op::Cancel:
      r.accepting=false;
      if(esp_bt_gap_cancel_discovery()!=ESP_OK)++r.errors;
      r.changed=true;break;
    case Op::Connect:{
      r.intentional=r.speakerChosen=false;
      r.dialing=p.current;r.manual=p.manual;
      r.beforePs=powerMode();r.duringPs=r.afterPs=-1;
      r.btBase=r.reportedBt+pendingBt();
      r.spBase=r.reportedSpeaker+speakerPcm.pendingUnderruns();
      r.latest=LinkEvidence{};r.mediaReady=false;
      auto& reserve=r.reserve;
      const unsigned id=r.preparingId;
      const auto gate=radioHealth::snapshotGate();
      r.preparingId=0;
      if(!id){
        r.rxAt=radioHealth::pausedBytes.load();
        r.heldAt=radioHealth::pauseMs.load();
      }
      r.dialAt=millis();p.since=r.dialAt;
      r.page.begin(r.dialAt,netFill(),stationRevision.load(),radioRx.session.load(),id?r.prepareRx:radioHealth::rxBytes.load());
      if(id && reserve.budget && (streamBlock(reserve,r.page.session,r.page.station) ||
         !radioHealth::commitQuiet(id,r.page.before,p.attempts))){
        radioHealth::stopQuiet(id);
        reserve.reject("prep_guard");
      }
      const unsigned budget=reserve.budget;
      auto& attempt=r.log.live;
      attempt=Attempt{};
      attempt.n=p.attempts;attempt.quiet=budget!=0;
      attempt.bonded=r.beforeBond;label(attempt.name,p.current);
      r.checkedPeer={};
      r.dedicated=p.pairOnly==p.current.id;
      if(r.dedicated)p.notice="Pairing only";
      r.inspectBond=false;
      radioHealth::negotiating=true;
      portENTER_CRITICAL(&lock);
      pairingGate.begin(p.attempts);
      sig.pairingOnly=r.dedicated;
      r.trace.begin(p.current.id,p.attempts,r.dialAt,r.dedicated,r.beforeBond);
      sig.peer=sig.expected=p.current.id;sig.closing=sig.linked=sig.ended=false;
      sig.detail=LinkEvidence{};sig.reasonPending=false;sig.handle=0xffff;
      sig.aclPending=true;sig.aclChanged=false;
      radioHealth::paging=true;
      portEXIT_CRITICAL(&lock);
      // Submit before taking diagnostic heap snapshots.
      bool accepted=true;
      if(r.dedicated)BTA_DmBondByTransport(p.current.id.bytes,1); // BR/EDR, asynchronous
      else accepted=esp_a2d_source_connect(p.current.id.bytes)==ESP_OK;
      if(!accepted){
        tracePeer(p.current.id.bytes,"API rejected");
        portENTER_CRITICAL(&lock);sig.expected={};sig.aclPending=false;pairingGate.close();portEXIT_CRITICAL(&lock);
        radioHealth::releasePage();
      }else if(radioHealth::paging.load())r.duringPs=powerMode();
      auto& counts=r.counts[r.manual];
      if(!r.dedicated)counts.dial(r.firstPending?r.firstDue:r.dialAt,p.retries!=0);
      r.tryIndex=counts.index;
      r.firstPending=false;
      r.pageEvent(budget?"dial-quiet":"dial-live");
      auto& entry=r.history[(r.head-1)%12];
      entry.decision=reserve.decision;entry.refillPending=reserve.recovering;
      entry.slack=reserve.slackMs;entry.debt=reserve.debt;
      entry.ack=id && gate.acked?int(gate.ackAt-gate.requested):-1;
      entry.lead=id && gate.acked?r.dialAt-gate.ackAt:0;
      entry.remaining=budget && r.dialAt-gate.requested<budget?budget-(r.dialAt-gate.requested):0;
      entry.extra=r.retryGate.waited;
      entry.backoff=p.retries?r.lastBackoff:0;
      entry.downAge=r.lastDown?int(r.dialAt-r.lastDown):-1;
      const int index=p.list.find(p.current.id);
      entry.seenAge=index>=0 && r.seenAt[index]?int(r.dialAt-r.seenAt[index]):-1;
      r.retryGate.reset();
      if(!accepted){
        attempt.stage=Stage::Api;r.log.enqueue();
        counts.finish(false,false);
        p.gone(now,-1,esp_random());r.lastBackoff=p.waiting?p.retryAt-now:0;
        ++r.errors;r.record("api-failed");
        r.history[(r.head-1)%12].terminal=true;
      }
      break;
    }
    case Op::Disconnect:
      r.intentional=!p.timedOut;r.speakerChosen=r.intentional && !p.saved.enabled;
      radioHealth::releasePage();
      portENTER_CRITICAL(&lock);sig.closing=true;pairingGate.close();portEXIT_CRITICAL(&lock);
      tracePeer(p.current.id.bytes,p.timedOut?"App timeout":"App cancel");
      if(r.dedicated){
        BTA_DmBondCancel(p.current.id.bytes);
        p.stopRetries=3; // Single cancel, then bounded drain in advance().
      }else if(esp_a2d_source_disconnect(p.current.id.bytes)!=ESP_OK)++r.errors;
      if(p.timedOut)r.log.live.stage=Stage::Timeout;
      else if(!refused(r.log.live.stage) && r.log.live.stage!=Stage::AuthError)
        r.log.live.stage=Stage::Cancelled;
      r.log.enqueue();
      r.record(p.timedOut?"app-timeout":"cancel");break;
    case Op::Remove:removeBond(p);r.changed=true;break;
    case Op::None:break;
  }
}
static bool service(uint32_t now,bool allow,bool live,bool started){
  if(!rt)return false;
  auto& r=*rt;
  auto& p=r.policy;
  if(!r.changed && !r.startup && !p.saved.enabled && !p.erase.valid())return false; // no idle polling
  r.shown=p.saved.enabled!=0;
  start(now,allow);
  if(r.initialized){
    advance(p,now);
    if(p.phase==Phase::Dialing || p.phase==Phase::Linked || r.editor.c.valid())servicePair(r,allow);
    if(r.inspectBond && p.active()){
      r.inspectBond=false;
      r.log.live.bonded=bonded(p.current.id);
    }
    // No heap walks while connected or playing normally.
    if((p.pendingScan || p.scanning() || (p.phase==Phase::Idle && p.target.id.valid())) &&
       (!r.lastCheck || now-r.lastCheck>=250)){
      const auto caps=MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT;
      r.room=heap_caps_get_free_size(caps)>=16384 && heap_caps_get_largest_free_block(caps)>=4096;
      r.lastCheck=now;
    }
    const bool room=r.room;
    if(p.pendingScan && !room && !p.scanning()){p.pendingScan=false;p.notice="Low memory";r.changed=true;}
    if(!room && p.phase==Phase::Idle && p.target.id.valid())p.notice="Low memory";
    const bool readyToDial=allow && room && p.phase==Phase::Idle && p.saved.enabled && !p.removingOther &&
      p.target.id.valid() && !p.pendingScan && !p.erase.valid() &&
      (!p.waiting || int32_t(now-p.retryAt)>=0);
    if(readyToDial && r.drain && !r.waitingAcl){
      r.record("dial-deferred");
      auto& wait=r.history[(r.head-1)%12];
      wait.decision=r.teardown.pending?"acl_teardown":"acl_pending";
      wait.attempt=0;wait.startFill=netFill();wait.budget=wait.floor=0;
      wait.refillPending=r.reserve.recovering;wait.slack=wait.debt=0;
    }
    r.waitingAcl=readyToDial && r.drain;
    bool candidate=readyToDial && !r.drain;
    // Before requesting quiet time, once per target. Never use dedicated
    // bonding to overwrite an existing key or an unreadable key database.
    if(!candidate)r.checkedPeer={};
    else if(p.target.id!=r.checkedPeer){
      r.checkedPeer=p.target.id;
      r.beforeBond=bonded(p.target.id);
    }
    if(candidate && !p.checkPairKey(r.beforeBond)){candidate=false;r.changed=true;}
    const bool streaming=netOnline.load() && !boundary.load() && !stationPcmPaused &&
      !recoveryPrefill && !parked && netWanted.load();
    const bool defer=prepareDial(r,now,candidate,streaming);
    r.page.sample(now,radioHealth::rxBytes.load());
    auto op=p.poll(now,!r.drain,allow && room && !defer && !p.removingOther,started);
    // Decide from the same locked snapshot as advance(). The atomic
    // priority bit may already reflect a newer BTC callback.
    if(r.page.active){
      const unsigned tick=millis(),revision=stationRevision.load(),session=radioRx.session.load();
      const char* why=r.page.releaseReason(tick,revision,session,p.phase==Phase::Closing,
        !allow || wifiHold.load(),boundary.load(),r.latest.acl,r.latest.sawLink,
        r.deferredEnd || p.phase==Phase::Idle);
      if(r.page.update(tick,netFill(),revision,session,radioHealth::rxBytes.load(),!why))
        r.finishPriority(why?why:"guard");
    }
    if(p.target.id!=r.lostPeer || !p.saved.enabled)r.recovering=false;
    perform(p,op,now);
    if(op==Op::Connect && p.phase!=Phase::Dialing){
      r.page.update(millis(),netFill(),stationRevision.load(),radioRx.session.load(),
                    radioHealth::rxBytes.load(),false);
      r.finishPriority("api");
    }
    // A fresh remote name request adds radio work. Wait until
    // media is ready before refreshing the connected device name.
    if(r.readName && p.active() && live && started){
      r.readName=false;
      if(esp_bt_gap_read_remote_name(p.current.id.bytes)!=ESP_OK)++r.errors;
    }
  }
  const bool connectedNow=live && p.phase==Phase::Linked;
  if(online.exchange(connectedNow)!=connectedNow)r.changed=true;
  save();
  publish(now,connectedNow);
  const bool handoff=p.handoff(connectedNow,started);
  if(handoff && !r.mediaReady){
    r.mediaReady=true;r.record("media");r.recovering=false;
    auto& a=r.log.live;
    a.stage=Stage::Playing;a.started=1;a.elapsed=millis()-r.dialAt;
    label(a.name,p.current);
    r.log.enqueue();
    auto& counts=r.counts[r.manual];
    if(counts.finish(true,false)){
      auto& entry=r.history[(r.head-1)%12];
      entry.sequence=int(entry.ms-counts.began);
    }
  }
  radioHealth::negotiating.store(r.preparingId || p.phase==Phase::Dialing || (p.active() && !handoff));
  return handoff;
}
static void diagnostics(PeriodicReport& out){
  if(!rt || (!rt->startup && !rt->coex))return;
  auto& r=*rt;
  const auto& p=r.policy;
  auto& guard=r.reserve;
  if(guard.recovering || guard.settled || guard.expired){
    out.printf("[PAGE REFILL] n=%u first_ms=%d restored_ms=%d elapsed=%u aac_low=%u target=%u state=%s\n",
      r.recoveryAttempt,guard.first?int(guard.firstMs):-1,guard.settled?int(guard.recoveredMs):-1,
      millis()-guard.releaseAt,guard.low,guard.baseline,
      guard.settled?"restored":guard.expired?"expired":"pending");
    guard.settled=false;
  }
  out.printf("[BT] enabled=%u phase=%u tries=%u ok=%u api_err=%u coex_guard=%u wifi_loss=%u scan_drop=%u init_stack=%u name=%.63s\n",
    unsigned(p.saved.enabled),unsigned(p.phase),p.attempts,p.connections,r.errors,r.coex,r.wifiInterruptions,
    r.overflow.load(),r.startup==2?r.initStack:0u,connected()?p.current.name:"-");
}
static bool event(PeriodicReport& out){
  if(!rt || !out.idle())return false;
  auto& delivery=workspace->delivery;
  if(delivery.ready.load(std::memory_order_acquire)){
    const auto& d=delivery.posted;
    out.printf("[PAGE TCP] n=%u session=%u route=%s resume_ms=%u first_ms=%d rx250=%u rx500=%u rx1000=%u idle_max=%u low_2s=%u recovery_ms=%d backlog=%u\n",
      d.n,d.session,d.tunnel?"WG":"direct",d.delay,d.first,d.rx250,d.rx500,d.rx1000,
      d.peakIdle,d.low,d.recovery,d.backlog);
    delivery.ready.store(false,std::memory_order_release);
    return out.publishEvent();
  }
  if(rt->tail==rt->head)return false;
  auto& e=rt->history[rt->tail++%12];
  out.printf("[BT MEM] %s t=%u free=%u largest=%u min=%u psram=%u\n",
             e.reason,e.ms,e.heap,e.block,e.low,e.ps);
  if(e.attempt)out.printf("[BT LINK] n=%u %s ms=%u acl_ms=%u hci=%d reason=%d auth=%d a2dp=%d retry_ms=%u\n",
    e.attempt,e.reason,e.elapsed,e.aclMs,e.detail.acl,e.detail.reason,e.detail.auth,e.detail.disc,e.retry);
  if(e.termination)out.printf("[BT END] n=%u source=%s reason=%d\n",
    e.attempt,e.termination,e.detail.reason);
  if(e.decision)out.printf("[PAGE DECISION] n=%u eligible=%u reason=%s aac=%u floor=%u budget_ms=%u refill_pending=%u slack_ms=%u debt=%u\n",
    e.attempt,unsigned(e.budget!=0),e.decision,e.startFill,e.floor,e.budget,
    unsigned(e.refillPending),e.slack,e.debt);
  if(e.decision && e.attempt){
    out.printf("[PAGE PREP] n=%u ack_ms=%d lead_ms=%u remaining_ms=%u down_ms=%d discovered_ms=%d\n",
      e.attempt,e.ack,e.lead,e.remaining,e.downAge,e.seenAge);
    if(e.backoff || e.tryIndex>1)out.printf("[PAGE RETRY] n=%u backoff_ms=%u extra_ms=%u result=%s\n",
      e.attempt,e.backoff,e.extra,e.budget?"quiet":"live");
  }
  if(e.sequence>=0)out.printf("[PAGE STARTED] n=%u sequence_ms=%d\n",e.attempt,e.sequence);
  if(e.sequence>=0 || e.terminal){
    const auto& c=rt->counts[e.manual];
    out.printf("[PAGE TOTAL] mode=%s first=%u/%u retry=%u/%u cancelled=%u/%u\n",
      e.manual?"manual":"automatic",c.started[0],c.completed(0),
      c.started[1],c.completed(1),c.cancelled[0],c.cancelled[1]);
  }
  if(e.pageEvent){
    out.printf("[PAGE] n=%u priority=%s target=%.63s ms=%u recovery_ms=%u\n",
      e.attempt,e.reason,*e.target?e.target:"unnamed",e.span,e.recovery);
#if CONFIG_ESP32_WIFI_SW_COEXIST_ENABLE || CONFIG_SW_COEXIST_ENABLE
    constexpr unsigned swCoex=1;
#else
    constexpr unsigned swCoex=0;
#endif
    out.printf("[PAGE PLAN] n=%u mode=%s try=%u Bps=%u budget_ms=%u floor=%u rf_api=not_called\n",
      e.attempt,e.manual?"manual":"automatic",e.tryIndex,e.consume,e.budget,e.floor);
    out.printf("[PAGE NET] sw_coex=%u rf=default aac=%u/%u/%u paused_ms=%u quiet_rx=%u pre_Bps=%u rx_bytes=%u\n",
      swCoex,e.startFill,e.lowFill,e.endFill,e.held,e.pausedRx,e.rate,e.rx);
  }else if(e.recovery)out.printf("[BT RECOVERY] n=%u ms=%u state=%s\n",e.attempt,e.recovery,e.reason);
  if(e.attempt && (e.pageEvent || e.detail.sawMedia || e.detail.sawLink || e.detail.disc>=0)){
    out.printf("[LINK TIME] n=%u ps=%d/%d/%d a2dp_ms=%d media_ms=%d start_ms=%d under_bt_sp=%u/%u\n",
      e.attempt,e.ps0,e.ps1,e.ps2,e.profileMs,e.mediaMs,
      e.mediaMs>=0 && e.profileMs>=0?e.mediaMs-e.profileMs:-1,e.btUnder,e.spUnder);
    if(e.pageEvent && strncmp(e.reason,"dial-",5)!=0)
      out.printf("[PAGE STACK] n=%u loop=%u ctrl=%d btu=%d app=%d\n",e.attempt,
        unsigned(uxTaskGetStackHighWaterMark(nullptr)),btStackMinimum("btController"),
        btStackMinimum("BTU_TASK"),btStackMinimum("BtAppT"));
  }
  return out.publishEvent();
}
} // namespace radioBt
