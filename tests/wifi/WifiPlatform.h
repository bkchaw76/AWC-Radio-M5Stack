#pragma once
#include <algorithm>
#include <atomic>
#include "WifiFrame.h"
#include "WifiResponse.h"
#include "WifiScanAdapter.h"

enum {ARDUINO_EVENT_MAX,ARDUINO_EVENT_WIFI_SCAN_DONE,ARDUINO_EVENT_WIFI_STA_CONNECTED,
      ARDUINO_EVENT_WIFI_STA_GOT_IP,ARDUINO_EVENT_WIFI_STA_DISCONNECTED};
struct arduino_event_t {
  int event_id;
  struct {struct {unsigned status;} wifi_scan_done;} event_info;
};
struct wifi_config_t {int unused;};
enum {WIFI_IF_STA,WL_IDLE_STATUS,WL_NO_SSID_AVAIL,WL_CONNECT_FAILED};
namespace remote {
static Probe* active=nullptr;
static unsigned reaped=0;
static bool rejectStart=false;
inline bool Probe::reap() {
  assert(active==this && !running() && !input.valid());
  ++reaped;
  active=nullptr;
  return true;
}
inline bool Probe::start(const Credentials& pair) {
  if(rejectStart || active || state.load()!=Result::Idle) return false;
  input=pair;stop=false;stations=0;state=Result::Running;
  active=this;
  return true;
}
}
namespace fake {
static bool ip=false,workers=false,held=false,play=false;
static int joins=0,bootCalls=0,probeResult=0;
static void (*dispatch)(arduino_event_t*)=nullptr;
inline void emit(int id) {
  arduino_event_t e{};
  e.event_id=id;
  dispatch(&e);
}
}
inline int esp_wifi_sta_get_ap_info(wifi_ap_record_t*) {return fake::ip?ESP_OK:1;}
inline int esp_wifi_set_config(int,wifi_config_t*) {return ESP_OK;}
struct Station {
  void persistent(bool b) {assert(!b);}
  void setAutoReconnect(bool b) {assert(!b);}
  void onEvent(void (*cb)(arduino_event_t*)) {fake::dispatch=cb;}
  void setSleep(bool b) {assert(b);}
  void disconnect(bool,bool) {fake::ip=false;}
  void setMinSecurity(int) {}
  void begin(char*,char*) {++fake::joins;}
  int status() {return WL_IDLE_STATUS;}
  const unsigned* localIP() {static unsigned ip[4]={};return ip;}
  int RSSI(){return -50;}
  int channel(){return 1;}
} static WiFi;
struct Device {
  struct {
    enum { TOUCH_MAX_POINTS=5 };
    struct Point {unsigned id;int x,y;bool down;bool isPressed() const {return down;}};
    Point point{};
    unsigned getCount() const {return point.down?1:0;}
    Point getTouchPointRaw(unsigned) const {return point;}
    Point getDetail(unsigned) const {return point;}
  } Touch;
} static M5;
namespace radioWifi {
static std::atomic<uint32_t> scanEvent{0},ipEvent{0},downEvent{0},association{0},passed{0},downAssociation{0};
inline bool startDriver() {return true;}
inline bool hasIP() {return fake::ip;}
inline bool associated(const Profile& p) {return fake::ip && p.ssid[0];}
inline bool authenticated(const Profile& p) {return associated(p);}
inline void wakeDisplay() {}
inline void suspendRadio() {assert(!fake::held);fake::held=true;}
inline bool released() {return fake::workers && fake::held;}
inline void releaseRadio(bool play) {
  assert(released());fake::held=false;fake::play=play;
}
inline bool bootRadio(Bootstrap& b,JsonArray rows) {
  assert(rows.size()==1);
  ++fake::bootCalls;
  return b.run([](Bootstrap::Stage){return true;});
}
struct CatalogueAllocator : ArduinoJson::Allocator {
  void* allocate(size_t n) override {return malloc(n);}
  void* reallocate(void* p,size_t n) override {return realloc(p,n);}
  void deallocate(void* p) override {free(p);}
};
struct Probe : CatalogueResponse {
  char data[64]="x[{\"name\":\"Test\",\"tracks\":0}]";
  bool begin(uint32_t) {payload=1;size=strlen(data);return true;}
  int poll(uint32_t) {return fake::probeResult;}
  void closeSocket() {}
  void end() {}
};
struct Panel {Frame staging{};bool publish(){return true;}};
}
