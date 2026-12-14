#include "WifiManager.h"

#ifndef AWC_WIFI_TEST
// Pinned WiFiGeneric.cpp queue entry point. The IDF event loop forwards
// markers just as it forwards STA events. loopTask never waits on a queue.
extern esp_err_t postArduinoEvent(arduino_event_t* data);
ESP_EVENT_DEFINE_BASE(AWC_WIFI_FENCE);

// These are the only two implicit WiFiGeneric.cpp calls we replace. They
// are undefined cross-object references in the pinned .54 archive. CI checks
// both the archive and final ELF. No driver or Bluetooth SDK source patch.
// No Arduino scan API is used. The event still reaches our onEvent callback.
extern "C" void __wrap__ZN13WiFiScanClass9_scanDoneEv() {}
// Prevent the unconditional first-failure reconnect from bypassing
// cancellation. Explicit connections use the SSID + password overload.
extern "C" wl_status_t __wrap__ZN12WiFiSTAClass5beginEv(WiFiSTAClass*) {
  return WL_DISCONNECTED;
}

namespace radioWifi {
std::atomic_flag Panel::lock=ATOMIC_FLAG_INIT;
std::atomic<bool> Panel::visible{false};
namespace {
std::atomic<uint32_t> scanEvent{0},ipEvent{0},downEvent{0};
std::atomic<uint32_t> association{0},passed{0},downAssociation{0};
void forwardFence(void*,esp_event_base_t,int32_t,void* data) {
  arduino_event_t mark{};
  mark.event_id=ARDUINO_EVENT_MAX; // no Arduino station/scan side effects
  memcpy(&mark.event_info,data,sizeof(uint32_t));
  postArduinoEvent(&mark); // allocation failure leaves the ticket unacknowledged
}
bool startDriver() {
  static bool registered=false;
  if(!WiFi.mode(WIFI_STA) || esp_wifi_set_storage(WIFI_STORAGE_RAM)!=ESP_OK) return false;
  if(!registered)
    registered=esp_event_handler_register(AWC_WIFI_FENCE,1,forwardFence,nullptr)==ESP_OK;
  return registered;
}
#else
namespace radioWifi {
namespace {
#endif
void event(arduino_event_t* e) {
  switch(e->event_id) {
    case ARDUINO_EVENT_MAX: {
      uint32_t ticket;
      memcpy(&ticket,&e->event_info,sizeof(ticket));
      passed.store(ticket);
      break;
    }
    case ARDUINO_EVENT_WIFI_SCAN_DONE:
      scanEvent.store(((scanEvent.load()+2u)&~1u) | unsigned(e->event_info.wifi_scan_done.status!=0));
      break;
    case ARDUINO_EVENT_WIFI_STA_CONNECTED:
      if(!++association) ++association;
      break;
    case ARDUINO_EVENT_WIFI_STA_GOT_IP: ipEvent.store(association.load());break;
    case ARDUINO_EVENT_WIFI_STA_DISCONNECTED:
      ipEvent.store(0);
      downAssociation.store(association.load());
      ++downEvent;
      break;
    default:break;
  }
}
#ifndef AWC_WIFI_TEST
bool hasIP() {return WiFi.status()==WL_CONNECTED && uint32_t(WiFi.localIP())!=0;}
bool associated(const Profile& p) {
  wifi_ap_record_t ap{};
  return esp_wifi_sta_get_ap_info(&ap)==ESP_OK &&
         p.matches(reinterpret_cast<const char*>(ap.ssid),classify(ap.authmode));
}
bool authenticated(const Profile& p) {
  if(!hasIP() || !associated(p)) return false;
  wifi_config_t live{};
  const bool ok=esp_wifi_get_config(WIFI_IF_STA,&live)==ESP_OK &&
    !strncmp(reinterpret_cast<const char*>(live.sta.ssid),p.ssid,sizeof(live.sta.ssid)) &&
    !strncmp(reinterpret_cast<const char*>(live.sta.password),p.key,sizeof(live.sta.password));
  wipe(&live,sizeof(live));
  return ok;
}
}
uint32_t markEvents() {
  static uint32_t ticket=0;
  if(!++ticket) ++ticket;
  return esp_event_post(AWC_WIFI_FENCE,1,&ticket,sizeof(ticket),0)==ESP_OK?ticket:0;
}
bool eventsPassed(uint32_t ticket) {return ticket && passed.load()==ticket;}
#else
}
#endif
namespace {
void safeName(char* out,const char* name) {
  unsigned i=0;
  for(;i<32 && name[i];++i) out[i]=uint8_t(name[i])<32?'?':name[i];
  out[i]=0;
}
}

void Manager::begin() {
  suspended=true;
  storageOK=store.load();
  WiFi.persistent(false);
  WiFi.setAutoReconnect(false);
  WiFi.onEvent(event);
  started=startDriver();
  WiFi.setSleep(true);
  if(!started) {view(Page::Message,"Wi-Fi initialization failed");return;}
  // Offline setup owns the LCD until the first successful bootstrap.
  automatic=true;
  startAuto();
}

void Manager::view(Page next,const char* note) {
  if(next==Page::Password || editing()) keyboard.reset();
  if(next!=Page::Password) remoteField=false;
  page=next;
  cursor=0;
  notice=note;
  dirty=true;
  lastRefresh=millis();
}
void Manager::home() {
  wipe(&candidate,sizeof(candidate));
  view(Page::Home,storageOK?nullptr:"Storage error. Check settings");
}
void Manager::enter() {
  manual=true;
  retryLater=background=false;
  if(phase!=Phase::Idle) {view(Page::Busy,"Connecting");return;}
  home();
}

void Manager::request(Action next) {
  if(!started) {
    started=startDriver();
    if(!started) {wipe(&candidate,sizeof(candidate));view(Page::Message,"Wi-Fi unavailable");return;}
    WiFi.setSleep(true);
    suspended=true;
  }
  background=(next==Action::Auto || next==Action::Retry) && !visible() && initialized();
  manual=!background;
  retryLater=false;
  action=next;
  automatic=background || next==Action::Auto;
  cancel=false;
  failure=nullptr;
  if(next!=Action::Select) wipe(&candidate,sizeof(candidate));
  if(initialized() && !suspended) {
    suspended=true;
    suspendRadio();
  }
  phase=Phase::Drain;
  since=millis();
  if(!automatic || visible()) view(Page::Busy,initialized()?"Pausing playback":"Preparing Wi-Fi");
}
void Manager::recover() {
  if(!idle() || visible() || !initialized() || suspended || retryLater || store.current.next(0)<0 ||
     millis()-lastAuto<10000 || hasIP()) return;
  request(Action::Auto);
  resume=hadPlayback; // preserve demand across link loss, including the cooldown
}
void Manager::startAuto() {
  tried=0;
  lastAuto=millis();
  const int index=store.current.next(tried);
  if(index<0) {
    phase=Phase::Idle;
    automatic=false;
    home();
  } else connectSlot(index,Action::Auto);
}
void Manager::connectSlot(int index,Action next) {
  slot=index;
  action=next;
  candidate=next==Action::Restore?current:store.current.list[index];
  if(next==Action::Auto) tried|=1u<<index;
  disconnect();
}
void Manager::disconnect() {
  cancel=false;
  phase=Phase::Disconnect;
  since=millis();
  downSerial=downEvent.load();
  barrier=0;
  WiFi.disconnect(false,false);
  online=false;
  server=false;
  if(!automatic || !initialized() || visible())
    view(Page::Busy,action==Action::Restore?"Restoring previous network":"Connecting");
}

void Manager::afterDrain() {
  if(scanner.lease.blocked()) {
    scanner.retry(millis());
    phase=Phase::Cleanup;
    view(Page::Busy,"Cleaning up scan");
    return;
  }
  if(cancel) {wipe(&candidate,sizeof(candidate));cancel=false;failure="Cancelled";checkServer();return;}
  switch(action) {
    case Action::Browse:
      if(scanner.begin(millis())) {
        phase=Phase::Scan;
        view(Page::Busy,"Scanning");
      } else {failure=scanner.error;checkServer();}
      break;
    case Action::Select: disconnect();break;
    case Action::Auto: startAuto();break;
    case Action::Forget: {
      const bool active=current.matches(store.current.list[selected].ssid,
                                        store.current.list[selected].security);
      storageOK=store.forget(selected);
      if(store.current.list[selected].ssid[0]) {failure="Forget failed";checkServer();break;}
      if(!active) {checkServer();break;}
      wipe(&current,sizeof(current));
      online=server=false;
      WiFi.disconnect(false,false);
      wifi_config_t blank{};
      if(esp_wifi_set_config(WIFI_IF_STA,&blank)!=ESP_OK) storageOK=false;
      startAuto();
      break;
    }
    case Action::Retry:checkServer();break;
    default:break;
  }
}

void Manager::failed(const char* why) {
  WiFi.disconnect(false,false);
  wipe(&candidate,sizeof(candidate));
  online=server=false;
  if(action==Action::Select && current.ssid[0]) {
    failure=why;
    connectSlot(-1,Action::Restore);
    return;
  }
  if(action==Action::Auto && !cancel) {
    int index=store.current.next(tried);
    if(index>=0) {connectSlot(index,Action::Auto);return;}
  }
  wifi_config_t blank{};
  esp_wifi_set_config(WIFI_IF_STA,&blank);
  phase=Phase::Idle;
  if(background && !cancel) {
    lastAuto=millis();
    retryLater=true;
    return;
  }
  cancel=automatic=false;
  view(Page::Message,action==Action::Restore?"Restore failed. Choose network":why);
}

void Manager::checkServer() {
  phase=Phase::Probe;
  cancel=false;
  online=hasIP() && associated(current);
  if(!online && (action==Action::Browse || action==Action::Retry) && current.ssid[0] && !background) {
    connectSlot(-1,Action::Restore);
    return;
  }
  server=false;
  if(!online || !probe.begin(millis())) {complete(false);return;}
  if(!automatic || visible() || !initialized()) view(Page::Busy,"Checking radio server");
}

void Manager::complete(bool reachable) {
  probe.closeSocket();
  phase=Phase::Idle;
  online=hasIP() && associated(current);
  server=false;
  const bool boot=!initialized();
  bool localFailure=false;
  if(reachable && online) {
    CatalogueAllocator memory;
    JsonDocument doc(&memory);
    server=probe.catalogue(probe.data,doc);
    // ArduinoJson 7 owns its parsed strings. Return the receive buffer
    // before allocating any audio resources.
    probe.end();
    if(doc.overflowed()) {localFailure=true;server=false;}
    if(server && boot) localFailure=!bootRadio(radio,doc.as<JsonArray>());
  } else probe.end();
  if(localFailure) {
    server=false;
    cancel=automatic=false;
    view(Page::Message,"Local radio init failed. Retry");
    return;
  }
  if(server) {
    if(!boot) {releaseRadio(resume);hadPlayback=resume;}
    suspended=false;
    manual=false;
    resume=false;
    if(boot && !storageOK) view(Page::Message,"Connected. Save failed");
    else if(boot || (automatic && !visible())) view(Page::Closed);
    else view(Page::Message,failure?failure:storageOK?"Connected":"Connected. Save failed");
  } else if(background && !cancel) {
    // A returning AP may precede the radio server. Retry the server alone
    // while associated, without disconnecting again or resuming old audio.
    retryLater=true;
    lastAuto=millis();
    return;
  } else {
    view(Page::Message,cancel?"Check cancelled. Retry":
                       online?"Connected. Server unavailable":
                       failure?failure:"Wi-Fi disconnected");
  }
  cancel=automatic=false;
  failure=nullptr;
}

void Manager::tick(bool wasPlaying) {
  const uint32_t now=millis();
  if(!suspended && !retryLater) {
    resume=wasPlaying;
    if(wasPlaying) hadPlayback=true;
  }
  switch(phase) {
    case Phase::Idle:
      if(retryLater && now-lastAuto>=(online?3000u:10000u)) {
        retryLater=false;
        if(!suspended) request(hasIP()?Action::Retry:Action::Auto);
        else if(hasIP()) checkServer();
        else startAuto();
      }
      break;
    case Phase::Drain:
      if(!initialized() || released()) afterDrain();
      else if(now-since>=8000) {
        // Never change AP under a busy worker or an unacknowledged reset.
        phase=Phase::Idle;
        automatic=false;
        wipe(&candidate,sizeof(candidate));
        cancel=false;
        view(Page::Message,"Worker busy. Retry");
      }
      break;
    case Phase::Cleanup:
    case Phase::Scan: {
      const auto s=scanEvent.load();
      scanner.poll(now,s,s&1,cancel);
      if(!scanner.running) {
        if(scanner.lease.blocked()) {
          wipe(&candidate,sizeof(candidate));
          phase=Phase::Idle;
          cancel=automatic=false;
          view(Page::Message,"Scan cleanup pending. Retry");
        } else if(phase==Phase::Cleanup) afterDrain();
        else if(scanner.error) {failure=scanner.error;checkServer();}
        else {phase=Phase::Idle;view(Page::List);}
      }
      break;
    }
    case Phase::Disconnect: {
      if(cancel) {failed("Cancelled");break;}
      if(now-since>=3000) {failed("Disconnect timed out");break;}
      wifi_ap_record_t ap{};
      if(now-since<200 || esp_wifi_sta_get_ap_info(&ap)==ESP_OK || hasIP()) break;
      // Arduino may still run its first-failure disconnect before our
      // callback. Drain both queues after link-down before starting a join.
      if(!barrier) {barrier=markEvents();break;}
      if(!eventsPassed(barrier)) break;
      if(downSerial!=downEvent.load()) {
        downSerial=downEvent.load();
        barrier=0;
        break;
      }
      attempt.begin(now,association.load());
      downSerial=downEvent.load();
      phase=Phase::Join;
      if(visible()) view(Page::Busy,action==Action::Restore?"Restoring previous network":"Authenticating");
      WiFi.setMinSecurity(candidate.security==Security::SAE?WIFI_AUTH_WPA3_PSK:WIFI_AUTH_WPA2_PSK);
      // begin() returns cached status, which can still describe the old AP.
      // Only fresh GOT_IP and live association can authorize a commit.
      WiFi.begin(candidate.ssid,candidate.key);
      break;
    }
    case Phase::Join: {
      const uint32_t ip=ipEvent.load();
      if(cancel || attempt.expired(now)) {failed(cancel?"Cancelled":"Connection timed out");break;}
      if(visible() && !ip && WiFi.status()==WL_IDLE_STATUS && notice &&
         strcmp(notice,"Waiting for IP")) {
        notice="Waiting for IP";dirty=true;
      }
      // A delayed disconnect may have changed the driver underneath us.
      // Only a subsequent live association can supersede it.
      if(downSerial!=downEvent.load()) attempt.baseline=downAssociation.load();
      const bool verified=ip && ip!=attempt.baseline && authenticated(candidate);
      if(attempt.accept(ip,verified,ip==ipEvent.load() && ip==association.load())) {
        online=true;
        WiFi.setSleep(true);
        if(action!=Action::Restore) storageOK=store.save(slot,candidate);
        current=candidate;
        wipe(&candidate,sizeof(candidate));
        checkServer();
      } else if(downSerial!=downEvent.load() && now-attempt.start>=1000 &&
                (WiFi.status()==WL_NO_SSID_AVAIL || WiFi.status()==WL_CONNECT_FAILED)) {
        failed(WiFi.status()==WL_NO_SSID_AVAIL?"Network unavailable":"Authentication failed");
      }
      break;
    }
    case Phase::Probe: {
      int rc=cancel || !hasIP()?-1:probe.poll(now);
      if(rc) complete(rc>0);
      break;
    }
  }
  if(page==Page::RemoteTest) {
    const bool disconnected=!hasIP() || downSerial!=downEvent.load();
    if(disconnected) test.cancel();
    const auto r=test.poll();
    if(r!=remote::Result::Running) {
      // Probe::finish wipes the worker copy. Keep the editor's pair for retry.
      account.verified=r==remote::Result::Success;
      showRemote(account.verified?nullptr:disconnected?"Wi-Fi disconnected":remote::status(r));
      cursor=account.verified?3:2;
    }
  }
  if(editing()) {
    if(keyboard.expire(now)) dirty=true;
  } else if(visible() && now-lastRefresh>=1000) {dirty=true;lastRefresh=now;}
  if(dirty) render();
}

int Manager::count() {
  switch(page) {
    case Page::Home:return 7;
    case Page::Remote:return 6;
    case Page::RemoteClear:return 2;
    case Page::List:return scanner.results.count+2;
    case Page::Saved: {
      int n=0;
      for(int i=0;i<slots;++i) if(store.current.list[i].ssid[0]) options[n++]=i;
      return n+1;
    }
    case Page::Options:return 5;
    case Page::Forget:
    case Page::Password:return 2;
    case Page::Message:return suspended?2:1;
    default:return 1;
  }
}
void Manager::join() {
  if(!validKey(candidate)) {
    notice="Use 8-63 chars or 64 hex digits";
    dirty=true;
    return;
  }
  request(Action::Select);
}
void Manager::acceptField() {
  if(!remoteField) {join();return;}
  if(!account.accept()) {
    notice=account.user?"Enter username without colon":"Enter password";
    dirty=true;
    return;
  }
  showRemote();
  cursor=account.user?1:2;
}
void Manager::showRemote(const char* message) {
  view(Page::Remote,message);
}
void Manager::choose() {
  switch(page) {
    case Page::Home:
      switch(cursor) {
        case 0:request(Action::Browse);break;
        case 1:view(Page::Saved);break;
        case 2:
          store.edit=store.current;
          store.edit.automatic^=1;
          storageOK=store.commit();
          home();break;
        case 3:view(Page::Status);break;
        case 4:
          if(hasIP()) {resume=true;request(Action::Retry);}
          else request(Action::Auto);
          break;
        case 5:
          account.reset();
          showRemote(remote::Store::load(account.draft)?nullptr:"Storage error. Clear to reset");
          break;
        case 6:back();break;
      }
      break;
    case Page::Remote:
      switch(cursor) {
        case 0:case 1:
          account.edit(cursor==0);
          remoteField=true;
          view(Page::Password);
          keyboard.visible=account.user;
          break;
        case 2:
          account.verified=false;
          downSerial=downEvent.load();
          if(!account.draft.valid()) showRemote("Enter username and password");
          else if(!hasIP()) {showRemote("Connect Wi-Fi first");cursor=2;}
          else if(playbackReady && !playbackReady()) {showRemote(lowAudio);cursor=2;}
          else if(test.start(account.draft)) view(Page::RemoteTest);
          else {showRemote("Insufficient resources");cursor=2;}
          break;
        case 3:
          if(!account.verified) {showRemote("Test connection before saving");cursor=2;}
          else if(remote::Store::save(account)) {account.saved();showRemote("Saved");}
          else {showRemote("Save failed. Check storage");cursor=3;}
          break;
        case 4:view(Page::RemoteClear);break;
        default:back();break;
      }
      break;
    case Page::RemoteClear:
      if(!cursor) showRemote();
      else if(remote::Store::clear()) {
        account.clearedSaved();
        showRemote("Saved credentials cleared");
      } else showRemote("Clear failed. Check storage");
      break;
    case Page::RemoteTest:back();break;
    case Page::List: {
      if(cursor==scanner.results.count) {request(Action::Browse);break;}
      if(cursor>scanner.results.count) {back();break;}
      const auto& row=scanner.results.items[cursor];
      if(row.security==Security::Unsupported) {
        notice="Unsupported security";dirty=true;break;
      }
      slot=store.current.find(row.ssid,row.security);
      if(slot>=0) {
        candidate=store.current.list[slot];
        join();break;
      }
      slot=store.current.empty();
      if(slot<0) {view(Page::Message,"Full. Forget a network first");break;}
      wipe(&candidate,sizeof(candidate));
      memcpy(candidate.ssid,row.ssid,sizeof(candidate.ssid));
      candidate.security=row.security;
      candidate.automatic=1;
      if(row.security==Security::Open) join();
      else view(Page::Password);
      break;
    }
    case Page::Saved:
      if(cursor==count()-1) {back();break;}
      selected=options[cursor];
      view(Page::Options);
      break;
    case Page::Options:
      switch(cursor) {
        case 0:
          slot=selected;
          candidate=store.current.list[slot];
          join();break;
        case 1:
          if(store.current.list[selected].security==Security::Open) {
            notice="Open network";dirty=true;break;
          }
          slot=selected;
          candidate=store.current.list[slot];
          wipe(candidate.key,sizeof(candidate.key));
          view(Page::Password);
          break;
        case 2:
          store.edit=store.current;
          store.edit.list[selected].automatic^=1;
          storageOK=store.commit();
          view(Page::Options,storageOK?"Saved":"Save failed");break;
        case 3:view(Page::Forget);break;
        case 4:back();break;
      }
      break;
    case Page::Forget:
      if(!cursor) back();
      else request(Action::Forget);
      break;
    case Page::Password:if(cursor) acceptField();else back();break;
    case Page::Message:
      if(suspended && !cursor) request(hasIP()?Action::Retry:Action::Auto);
      else back();
      break;
    default:back();break;
  }
}
void Manager::closeHeld() {
  wipe(&candidate,sizeof(candidate));
  if(suspended) {
    if(scanner.lease.blocked() || !released()) {
      view(Page::Message,scanner.lease.blocked()?"Scan cleanup pending. Retry":"Worker busy. Retry");
      return;
    }
    // The user can leave even after a failed/cancelled probe. Park the
    // output, retire this ticket and schedule a fresh, acknowledged retry.
    releaseRadio(false);
    suspended=false;
    online=hasIP();
    retryLater=online || store.current.next(0)>=0;
    lastAuto=millis();
    hadPlayback=retryLater && resume;
  }
  manual=false;
  view(Page::Closed);
}
void Manager::back() {
  if(!idle()) {cancel=true;dirty=true;return;}
  switch(page) {
    case Page::Home:
      if(suspended && !scanner.lease.blocked() && hasIP() && server && released()) request(Action::Retry);
      else if(initialized()) closeHeld();
      else view(Page::Status);
      break;
    case Page::List:
      if(!hasIP() && !current.ssid[0]) home();
      else request(Action::Retry);
      break;
    case Page::Options:view(Page::Saved);break;
    case Page::Forget:view(Page::Options);break;
    case Page::Remote:account.reset();home();cursor=5;break;
    case Page::RemoteClear:showRemote();cursor=4;break;
    case Page::RemoteTest:
      test.cancel();notice="Cancelling";dirty=true;break;
    case Page::Password:
      if(remoteField) {
        account.discard();
        showRemote();cursor=account.user?0:1;
        break;
      }
      wipe(&candidate,sizeof(candidate));
      if(suspended && initialized()) request(Action::Retry);
      else home();
      break;
    default:home();break;
  }
}
void Manager::input(bool left,bool right,bool select,bool hold) {
  if(!visible()) return;
  if(hold) {back();return;}
  if(editing()) {
    const int key=keyboard.sample(M5.Touch);
    if(key==Keyboard::Cancel) {back();return;}
    if(key==Keyboard::Join) {acceptField();return;}
    if(key) {keyboard.type(key,remoteField?account.field:candidate.key,millis());notice=nullptr;dirty=true;return;}
  }
  if(left || right) {
    const int n=count();
    cursor=(cursor+n+(left?-1:1))%n;
    dirty=true;
  } else if(select) choose();
}

void Manager::render() {
  auto& f=panel.staging;
  memset(&f,0,sizeof(f));
  f.page=page;
  f.cursor=cursor%6;
  const int n=count();
  const int first=cursor-f.cursor;
  auto title=[&](const char* s){snprintf(f.title,sizeof(f.title),"%s",s);};
  auto note=[&](const char* s){snprintf(f.note,sizeof(f.note),"%s",s);};
  char name[33]={};
  const bool connected=hasIP();
  if(connected) safeName(name,current.ssid);
  switch(page) {
    case Page::Closed:break;
    case Page::Home:
      title("Wi-Fi");
      if(connected) snprintf(f.note,sizeof(f.note),"Connected  %s",name);
      else note("Disconnected");
      if(first) {title("Wi-Fi    2/2");f.line(0,initialized()?"Back":"Offline status");break;}
      title("Wi-Fi    1/2");
      f.line(0,"Available Networks");
      f.line(1,"Saved Networks");
      f.line(2,store.current.automatic?"Auto Connect     On":"Auto Connect     Off");
      f.line(3,"Network Status");
      f.line(4,connected?"Retry radio / Play":"Retry saved networks");
      f.line(5,"Remote Access");
      break;
    case Page::Remote:
      title("Remote Access");
      if(account.verified) snprintf(f.note,sizeof(f.note),"Verified   %u stations",test.stations);
      else note(remote::host);
      f.line(0,account.draft.user[0]?"Username     Set":"Username     Empty");
      f.line(1,account.draft.secret[0]?"Password      Set":"Password      Empty");
      f.line(2,"Test Connection");
      f.line(3,account.verified?"Save":"Save    (verify first)");
      f.line(4,"Clear Credentials");
      f.line(5,"Back");
      break;
    case Page::RemoteClear:
      title("Clear remote credentials?");
      note(remote::host);
      f.line(0,"Cancel");f.line(1,"Clear");
      break;
    case Page::RemoteTest:
      title("Testing remote access");
      note(remote::host);f.line(0,"Cancel");
      break;
    case Page::List:
    case Page::Saved:
      snprintf(f.title,sizeof(f.title),"%s    %d/%d",page==Page::List?"Available":"Saved",first/6+1,(n+5)/6);
      note(n==(page==Page::List?2:1)?"No networks":"* Connected    + Saved");
      for(int i=first;i<n && i<first+6;++i) {
        const int line=i-first;
        if(i==n-1) {f.line(line,page==Page::List?"Cancel":"Back");continue;}
        if(page==Page::List) {
          if(i==n-2) {f.line(line,"Scan Again");continue;}
          auto& row=scanner.results.items[i];
          safeName(name,row.ssid);
          char mark=connected && current.matches(row.ssid,row.security)?'*':
                    store.current.find(row.ssid,row.security)>=0?'+':' ';
          snprintf(f.rows[line],sizeof(f.rows[line]),"%c %s\t%s %d dBm",mark,name,
                   label(row.auth),int(row.rssi));
        } else {
          auto& p=store.current.list[options[i]];
          safeName(name,p.ssid);
          snprintf(f.rows[line],sizeof(f.rows[line]),"%c %s\t%s",
                   connected && current.matches(p.ssid,p.security)?'*':'+',name,p.automatic?"Auto":"Manual");
        }
      }
      break;
    case Page::Options:
      safeName(name,store.current.list[selected].ssid);
      title(name);
      f.line(0,"Connect");f.line(1,"Change password");
      f.line(2,store.current.list[selected].automatic?"Auto Connect     On":"Auto Connect     Off");
      f.line(3,"Forget network");f.line(4,"Back");
      break;
    case Page::Forget:
      title("Forget network?");
      safeName(name,store.current.list[selected].ssid);note(name);
      f.line(0,"Cancel");f.line(1,"Forget and disconnect");break;
    case Page::Password:
      f.remoteField=remoteField;
      if(remoteField) title(account.user?"Remote username":"Remote password");
      else {safeName(name,candidate.ssid);title(name);}
      f.keys=keyboard.page;
      f.password=PasswordField{};
      keyboard.format(f.password,remoteField?account.field:candidate.key,millis());
      break;
    case Page::Status: {
      title("Network Status");note(connected?name:"Disconnected");
      f.line(0,"Back");
      if(connected) {
        const auto ip=WiFi.localIP();
        snprintf(f.rows[1],sizeof(f.rows[1]),"IP   %u.%u.%u.%u",unsigned(ip[0]),unsigned(ip[1]),unsigned(ip[2]),unsigned(ip[3]));
        snprintf(f.rows[2],sizeof(f.rows[2]),"Signal   %d dBm",int(WiFi.RSSI()));
        snprintf(f.rows[3],sizeof(f.rows[3]),"Channel   %d",int(WiFi.channel()));
        f.line(4,"Link speed   N/A");
        f.line(5,server?"Radio server   Available":"Radio server   Unverified");
      }
      break;
    }
    case Page::Busy:
      title("Wi-Fi");
      f.line(0,"Cancel");
      if(phase==Phase::Scan) snprintf(f.rows[1],sizeof(f.rows[1]),"Channel %u   Found %d",scanner.channel,scanner.results.count);
      break;
    case Page::Message:
      title("Wi-Fi");
      if(connected && action==Action::Restore && !suspended) f.line(3,"Previous network restored");
      if(suspended) {f.line(0,"Retry");f.line(1,"Back");}
      else f.line(0,"Back");
      break;
  }
  if(notice) note(notice);
  if(cancel) note("Cancelling");
  const bool published=panel.publish();
  f.scrub(); // also when the display mailbox was busy
  if(published) {dirty=false;wakeDisplay();}
}
} // namespace radioWifi
