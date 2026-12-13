#pragma once
#include <cstdlib>
#include <cstdio>
#include <cassert>
#include "EspErrors.h"
namespace fake {
static uint32_t now=0,marker=0,ack=0;
static unsigned freeBytes=40000,largest=16000,allocations=0,starts=0,stops=0,clears=0;
static bool failStop=false,failClear=false,failGet=false;
}
inline uint32_t millis() {return fake::now;}
struct Console {template<class... Args> void printf(const char*,Args...) {}};
static Console Serial;
enum {MALLOC_CAP_INTERNAL=1,MALLOC_CAP_SPIRAM=2,MALLOC_CAP_8BIT=4,WIFI_SCAN_TYPE_PASSIVE=1};
enum wifi_auth_mode_t {WIFI_AUTH_OPEN,WIFI_AUTH_WEP,WIFI_AUTH_WPA_PSK,WIFI_AUTH_WPA2_PSK,
  WIFI_AUTH_WPA_WPA2_PSK,WIFI_AUTH_WPA3_PSK,WIFI_AUTH_WPA2_WPA3_PSK,WIFI_AUTH_WPA2_ENTERPRISE};
struct wifi_ap_record_t {char ssid[33];int8_t rssi;wifi_auth_mode_t authmode;char pad[40];};
struct wifi_country_t {unsigned schan,nchan;};
struct wifi_scan_config_t {
  unsigned channel,scan_type,home_chan_dwell_time;
  struct {unsigned passive;} scan_time;
};
inline unsigned heap_caps_get_free_size(unsigned) {return fake::freeBytes;}
inline unsigned heap_caps_get_largest_free_block(unsigned) {return fake::largest;}
inline unsigned heap_caps_get_minimum_free_size(unsigned) {return 0;}
inline bool esp_ptr_external_ram(const void*) {return true;}
inline void* heap_caps_malloc(size_t n,unsigned) {++fake::allocations;return malloc(n);}
inline void* heap_caps_realloc(void* p,size_t n,unsigned) {return realloc(p,n);}
inline void heap_caps_free(void* p) {
  if(p) {assert(fake::allocations);--fake::allocations;free(p);}
}
inline int esp_wifi_get_country(wifi_country_t* c) {c->schan=c->nchan=1;return ESP_OK;}
inline int esp_wifi_scan_start(wifi_scan_config_t* cfg,bool sync) {
  assert(!sync && cfg->channel==1 && cfg->scan_type==WIFI_SCAN_TYPE_PASSIVE);
  ++fake::starts;
  return ESP_OK;
}
inline int esp_wifi_scan_get_ap_records(uint16_t* n,wifi_ap_record_t*) {
  assert(*n==32);*n=0;return fake::failGet;
}
inline int esp_wifi_scan_stop() {++fake::stops;return fake::failStop;}
inline int esp_wifi_clear_ap_list() {++fake::clears;return fake::failClear;}
namespace radioWifi {
inline uint32_t markEvents() {return ++fake::marker;}
inline bool eventsPassed(uint32_t ticket) {return ticket && fake::ack==ticket;}
}
