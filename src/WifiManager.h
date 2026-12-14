#pragma once
#include "WifiPolicy.h"
#include "WifiStore.h"
#include "RemoteStore.h"
#ifdef AWC_WIFI_TEST
#include "WifiPlatform.h"
#else
#include <WiFi.h>
#include <algorithm>
#include "WifiPanel.h"
#include "WifiProbe.h"
#endif

namespace radioWifi {
// loopTask hooks into .54's existing worker and codec ownership.
void suspendRadio();
bool released();
void releaseRadio(bool play);
bool bootRadio(Bootstrap& boot,JsonArray stations);
void wakeDisplay();

enum class Phase : uint8_t { Idle, Drain, Cleanup, Scan, Disconnect, Join, Probe };
enum class Action : uint8_t { Browse, Select, Restore, Forget, Retry, Auto };
class Manager {
 public:
  Panel panel;
  // Installed by the player once boot has completed. Offline provisioning
  // has no playback or HTTP task and uses the original resource checks.
  bool (*playbackReady)()=nullptr;
  bool testing() const {return page==Page::RemoteTest;}
  const char* tlsPhase() const {return remote::label(test.observed.load());}
  bool emitTls(PeriodicReport* out) {return test.emit(out);}
  bool visible() const {return page!=Page::Closed;}
  bool intentional() const {return visible() || (manual && (suspended || phase!=Phase::Idle));}
  bool initialized() const {return radio.state==Startup::Ready;}
  bool editing() const {return page==Page::Password;}
  bool idle() const {return phase==Phase::Idle;}
  void begin();
  void enter();
  void tick(bool wasPlaying);
  void input(bool left,bool right,bool select,bool back);
  void recover();
 private:
  Store store;
  Scanner scanner;
  Probe probe;
  Keyboard keyboard;
  remote::Editor account;
  remote::Probe test;
  bool remoteField=false;
  void acceptField();
  void showRemote(const char* message=nullptr);
  Profile candidate{},current{};
  Attempt attempt;
  Bootstrap radio;
  bool manual=false,hadPlayback=false;
  uint32_t barrier=0;
  Phase phase=Phase::Idle;
  Action action=Action::Auto;
  Page page=Page::Closed;
  int cursor=0,selected=-1,slot=-1;
  int options[slots]={};
  unsigned tried=0;
  bool background=false,retryLater=false;
  bool automatic=false,cancel=false,suspended=false,resume=false;
  bool dirty=false,storageOK=false,online=false,server=false,started=false;
  uint32_t since=0,lastRefresh=0,lastAuto=0,downSerial=0;
  const char* notice=nullptr;
  const char* failure=nullptr;
  void view(Page next,const char* note=nullptr);
  void render();
  int count();
  void choose();
  void join();
  void request(Action next);
  void afterDrain();
  void closeHeld();
  void connectSlot(int i,Action next);
  void disconnect();
  void failed(const char* why);
  void checkServer();
  void complete(bool reachable);
  void home();
  void startAuto();
  void back();
};
}
