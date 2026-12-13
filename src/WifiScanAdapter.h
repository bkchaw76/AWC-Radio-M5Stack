#pragma once
#include "WifiPolicy.h"
#include <Arduino.h>
#include <esp_wifi.h>
#include <esp_heap_caps.h>
#include <soc/soc_memory_layout.h>
#include <atomic>

namespace radioWifi {
constexpr unsigned internal=MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT;
inline void* external(size_t bytes) {
  void* p=heap_caps_malloc(bytes,MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT);
  if(p && esp_ptr_external_ram(p) &&
     esp_ptr_external_ram(static_cast<uint8_t*>(p)+bytes-1)) return p;
  heap_caps_free(p);
  return nullptr;
}
inline Security classify(wifi_auth_mode_t auth) {
  switch(auth) {
    case WIFI_AUTH_OPEN:return Security::Open;
    case WIFI_AUTH_WPA2_PSK:
    case WIFI_AUTH_WPA_WPA2_PSK:return Security::Personal;
    case WIFI_AUTH_WPA3_PSK:return Security::SAE;
    case WIFI_AUTH_WPA2_WPA3_PSK:return Security::Mixed;
    default:return Security::Unsupported;
  }
}
inline const char* label(unsigned auth) {
  switch(auth) {
    case WIFI_AUTH_OPEN:return "Open";
    case WIFI_AUTH_WEP:return "WEP";
    case WIFI_AUTH_WPA_PSK:return "WPA";
    case WIFI_AUTH_WPA2_PSK:return "WPA2";
    case WIFI_AUTH_WPA_WPA2_PSK:return "WPA/2";
    case WIFI_AUTH_WPA3_PSK:return "WPA3";
    case WIFI_AUTH_WPA2_WPA3_PSK:return "WPA2/3";
    case WIFI_AUTH_WPA2_ENTERPRISE:return "EAP";
    default:return "Other";
  }
}
struct Scanner {
  static constexpr unsigned limit=32;
  static_assert(sizeof(wifi_ap_record_t)==80,"Recheck SDK scan budget");
  wifi_ap_record_t* records=nullptr;
  Results results{};
  ScanLease lease;
  uint32_t started=0,last=0,sampleAt=0;
  unsigned channel=0,end=0,low=0,smallest=0;
  bool running=false, broken=false;
  const char* error=nullptr;
  void sample(unsigned& freeBytes,unsigned& largest) {
    freeBytes=heap_caps_get_free_size(internal);
    largest=heap_caps_get_largest_free_block(internal);
    if(freeBytes<low) low=freeBytes;
    if(largest<smallest) smallest=largest;
  }
  void finish() {
    heap_caps_free(records);
    records=nullptr;
    running=false;
    unsigned f,b;
    sample(f,b);
    Serial.printf("[WIFI SCAN] n=%d ms=%u low=%u block_min=%u after=%u block=%u historical=%u cleanup=%d\n",
      results.count,unsigned(millis()-started),low,smallest,f,b,
      unsigned(heap_caps_get_minimum_free_size(internal)),!broken);
  }
  bool begin(uint32_t now,uint32_t serial) {
    if(running) return false;
    lease.late(serial);
    error=nullptr;
    results.count=0;
    if(broken || lease.quarantine) { error="Waiting for scan cleanup";return false; }
    low=smallest=UINT32_MAX;
    unsigned f,b;
    sample(f,b);
    Serial.printf("[WIFI SCAN] before=%u block=%u\n",f,b);
    if(!scanMemory(f,b,true)) {error="Low memory. Try later";return false;}
    wifi_country_t country{};
    if(esp_wifi_get_country(&country)!=ESP_OK || !country.schan || !country.nchan ||
       country.schan+country.nchan>15) {error="Invalid channel range";return false;}
    channel=country.schan;
    end=channel+country.nchan;
    records=static_cast<wifi_ap_record_t*>(external(limit*sizeof(*records)));
    if(!records) {error="No scan memory";return false;}
    started=now;
    last=now-50;
    sampleAt=now-20;
    return running=true;
  }
  void clearDriver() {
    if(esp_wifi_clear_ap_list()!=ESP_OK) {
      broken=true;
      error="Scan cleanup failed";
    }
  }
  // loopTask is the only collector. Never read records in the event task.
  void poll(uint32_t now,uint32_t serial,bool failed,bool cancel) {
    if(!running || (!cancel && now-sampleAt<20)) return;
    sampleAt=now;
    unsigned f,b;
    sample(f,b);
    if(!error) {
      if(cancel) error="Scan cancelled";
      else if(now-started>=8000) error="Scan timed out";
      else if(!scanMemory(f,b,false)) error="Scan memory pressure";
    }
    if(lease.take(serial)) {
      uint16_t n=limit;
      if(failed || error || esp_wifi_scan_get_ap_records(&n,records)!=ESP_OK) {
        clearDriver();
        if(!error) error="Scan failed";
      } else {
        for(unsigned i=0;i<n && i<limit;++i) {
          const auto& ap=records[i];
          Result row{};
          memcpy(row.ssid,ap.ssid,32);
          row.rssi=ap.rssi;
          row.security=classify(ap.authmode);
          row.auth=uint8_t(ap.authmode);
          results.add(row);
        }
      }
      last=now;
      ++channel;
    }
    if(lease.pending) {
      if(error && lease.stop(now)) {
        const auto rc=esp_wifi_scan_stop();
        if(rc!=ESP_OK) Serial.printf("[WIFI SCAN] stop=%d\n",int(rc));
      }
      if(lease.lost(now)) {
        // A lost event must never satisfy a future scan. No driver pointer
        // references our records. Only get_ap_records uses that allocation.
        clearDriver();
        lease.retire();
        finish();
      }
      return;
    }
    if(error || channel>=end) {finish();return;}
    if(now-last<50) return;
    wifi_country_t current{};
    if(esp_wifi_get_country(&current)!=ESP_OK || channel<current.schan ||
       channel>=current.schan+current.nchan) {
      error="Channel range changed";finish();return;
    }
    wifi_scan_config_t cfg{};
    cfg.channel=uint8_t(channel);
    cfg.scan_type=WIFI_SCAN_TYPE_PASSIVE;
    cfg.scan_time.passive=130;
    cfg.home_chan_dwell_time=30;
    if(!lease.start(serial) || esp_wifi_scan_start(&cfg,false)!=ESP_OK) {
      lease.pending=false; // no accepted scan, no list to collect
      error="Scan could not start";
      finish();
    }
  }
};
}
