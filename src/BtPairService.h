#pragma once
// Included inside radioBt. Only the decoder loop owns the editor and policy.
static void nextPrompt(Runtime& r){
  if(!++r.screenId)++r.screenId;
  r.editor.shown=r.screenId;
  r.changed=true;
}
static void dismiss(Runtime& r){
  r.editor.clear();
  r.paintedPrompt=0;
  r.changed=true;
  refreshSetup();
}
static void respond(Runtime& r,Reply decision){
  auto& p=r.policy;
  auto& e=r.editor;
  auto& c=e.c;
  bool yes=decision==Reply::Yes && p.desired();
  const unsigned now=millis();
  if(c.expired(now)){decision=Reply::Expired;yes=false;}
  portENTER_CRITICAL(&lock);
  const bool valid=sig.expected==c.peer && !sig.closing && pairingGate.answer(c,yes,now);
  portEXIT_CRITICAL(&lock);
  if(valid){
    esp_err_t result=ESP_OK;
    if(c.method==Method::Enter)
      result=esp_bt_gap_ssp_passkey_reply(c.peer.bytes,yes,yes?e.passkey():0);
    else if(c.method==Method::Pin || c.method==Method::Pin16)
      result=esp_bt_gap_pin_reply(c.peer.bytes,yes,yes?e.used:0,e.digits);
    else if(c.method==Method::Compare || c.method==Method::Consent)
      result=esp_bt_gap_ssp_confirm_reply(c.peer.bytes,yes);
    // A passkey notification has no affirmative reply. Reject by
    // cancelling the outgoing profile via the existing closing fence.
    if(!yes || result!=ESP_OK){
      portENTER_CRITICAL(&lock);
      pairingGate.close();
      portEXIT_CRITICAL(&lock);
      if(p.current.id==c.peer && p.desired())p.disconnect();
      auto& a=r.log.live;
      a.stage=result!=ESP_OK?Stage::ReplyError:decision==Reply::Expired?Stage::Expired:Stage::Rejected;
      p.notice=stageName(a.stage);
      r.log.enqueue();
    }else p.notice="Waiting for peer";
  }
  dismiss(r);
}
void pairInput(bool left,bool right,bool apply,bool back,bool touching){
  auto& r=*rt;
  auto& e=r.editor;
  if(!e.c.valid())return;
  // Require a complete release after the current challenge has
  // actually reached the LCD. Never inherit the device selection tap.
  if(r.paintedPrompt.load()!=e.shown)return;
  if(!e.released){
    if(!touching && !apply && !back && !left && !right)e.released=true;
    return;
  }
  if(!(left || right || apply || back))return;
  const auto result=e.input(millis(),left,right,apply,back);
  if(result!=Reply::Wait)respond(r,result);
  else{nextPrompt(r);refreshSetup();}
}
static void servicePair(Runtime& r,bool allow){
  auto& p=r.policy;
  auto& e=r.editor;
  Challenge current;
  portENTER_CRITICAL(&lock);
  current=pairingGate.pending;
  portEXIT_CRITICAL(&lock);
  const unsigned now=millis();
  if(e.c.valid()){
    if(p.phase==Phase::Dialing && p.current.id==e.c.peer)
      p.since+=now-r.pairTick;
    r.pairTick=now;
    if(current.id!=e.c.id)dismiss(r);
  }
  if(!current.valid())return;
  if(!e.c.valid()){
    e.start(current);r.pairTick=now;
    if(!allow || !logoWorker || !p.desired() || p.current.id!=current.peer ||
       current.attempt!=p.attempts || current.expired(now)){
      respond(r,current.expired(now)?Reply::Expired:Reply::No);return;
    }
    if(!setupPage.load()){
      resumeNowPlaying=nowPlayingPage.load();
      nowPlayingPage=false;
      setupDetails=false;
      setupChoice=SetupItem::Bluetooth;
      volumeNotice=volumeUi::hidden;
      setupPage=true;
    }
    if(!visible())r.menu.open();
    nextPrompt(r);refreshSetup();
  }else if(current.expired(now) || !allow || !p.desired()){
    respond(r,current.expired(now)?Reply::Expired:Reply::No);
  }
}
static int8_t bonded(Address peer){
  esp_bd_addr_t list[16];
  int n=esp_bt_gap_get_bond_device_num();
  if(n<0 || n>16 || (n && esp_bt_gap_get_bond_device_list(&n,list)!=ESP_OK))return -1;
  for(int i=0;i<n;++i)if(address(list[i])==peer)return 1;
  return 0;
}
static bool refused(Stage stage){
  return stage==Stage::Expired || stage==Stage::Rejected || stage==Stage::ReplyError;
}
static void observeAttempt(Runtime& r,const Signals& e,Method method,Search search,unsigned now){
  auto& a=r.log.live;
  if(!a.n || (a.started && !e.ended && !e.reasonPending && !e.authFailed && !e.aclChanged &&
     a.auth==e.detail.auth && a.search==search && a.method==method))return;
  const auto& d=e.detail;
  const bool newResult=a.auth!=d.auth || a.search!=search;
  a.method=method;a.search=search;
  if(e.reasonPending && d.reason>=0)r.lastDrop=d.reason;
  a.reason=r.lastDrop;
  a.disc=d.disc;
  a.auth=d.auth;a.acl=d.acl;
  if(d.acl>=0)a.aclMs=int32_t(d.aclAt-r.dialAt);
  if(d.sawLink)a.linked=1;
  if(d.sawMedia)a.started=1;
  const bool active=r.policy.phase==Phase::Dialing || r.policy.phase==Phase::Linked;
  if(!a.started && active)a.elapsed=now-r.dialAt;
  if(!refused(a.stage) && a.stage!=Stage::Api && a.stage!=Stage::Timeout){
    if(d.acl==4)a.stage=Stage::Failed;
    else if(e.authFailed || d.auth>0)a.stage=Stage::AuthError;
    else if(e.ended || (active && e.reasonPending))
      a.stage=!r.policy.desired()?Stage::Cancelled:a.linked?Stage::Lost:Stage::Failed;
    else if(active && a.stage!=Stage::Lost && a.stage!=Stage::Cancelled)
      a.stage=a.started?Stage::Playing:a.linked?Stage::Media:
        method!=Method::None && d.auth<0?Stage::Pairing:
        d.acl<0?Stage::Page:search==Search::Looking?Stage::Services:Stage::Profile;
  }
  if((e.authFailed || e.ended || e.reasonPending || ((e.aclChanged || newResult) && !active)) && !r.deferredEnd)
    r.log.enqueue();
}
