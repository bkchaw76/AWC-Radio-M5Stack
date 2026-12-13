#pragma once
#include "WifiPolicy.h"
#ifdef AWC_WIFI_TEST
#include "ScanPlatform.h"
#else
#include <Arduino.h>
#include <esp_wifi.h>
#include <esp_heap_caps.h>
#include <soc/soc_memory_layout.h>
#endif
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
// Marker crosses the IDF queue and then the pinned Arduino queue.
uint32_t markEvents();
bool eventsPassed(uint32_t ticket);
struct ScanDriver {
  bool stop() {return esp_wifi_scan_stop()==ESP_OK;}
  bool clear() {return esp_wifi_clear_ap_list()==ESP_OK;}
  uint32_t mark() {return markEvents();}
  bool passed(uint32_t ticket) {return eventsPassed(ticket);}
};
struct Scanner {
  ScanDriver driver;
  uint32_t cleanupAt=0;
  bool cleaning=false;
  static constexpr unsigned limit=32;
  static_assert(sizeof(wifi_ap_record_t)==80,"Recheck SDK scan budget");
  wifi_ap_record_t* records=nullptr;
  Results results{};
  ScanLease lease;
  uint32_t started=0,last=0,sampleAt=0;
  unsigned channel=0,end=0,low=0,smallest=0;
  bool running=false;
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
      unsigned(heap_caps_get_minimum_free_size(internal)),!lease.blocked());
  }
  bool begin(uint32_t now) {
    if(running) return false;
    cleaning=false;
    error=nullptr;
    results.count=0;
    if(lease.blocked()) { error="Waiting for scan cleanup";return false; }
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
  void retry(uint32_t now) {
    // Reissue a missing marker only on an explicit retry. Never assume
    // its timeout is proof of driver completion.
    lease.fence=0;
    cleaning=running=true;
    started=cleanupAt=now;
    sampleAt=now-100;
    error="Scan stopped";
  }
  // loopTask is the only collector. Never read records in the event task.
  void poll(uint32_t now,uint32_t serial,bool failed,bool cancel) {
    if(!running || now-sampleAt<(cleaning?100u:20u)) return;
    sampleAt=now;
    unsigned f,b;
    sample(f,b);
    if(!error) {
      if(cancel) error="Scan cancelled";
      else if(now-started>=8000) error="Scan timed out";
      else if(!scanMemory(f,b,false)) error="Scan memory pressure";
    }
    if(!error && lease.take(serial)) {
      uint16_t n=limit;
      if(failed || esp_wifi_scan_get_ap_records(&n,records)!=ESP_OK) {
        error="Scan failed";
      } else {
        lease.dirty=false; // get_ap_records consumed the entire driver list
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
    if(error) {
      if(!cleaning) {cleaning=true;cleanupAt=now;}
      if(!lease.cleanup(driver,serial)) {
        if(now-cleanupAt<1500) return;
        error="Scan cleanup pending. Retry";
      }
      finish();
      return;
    }
    if(lease.pending) return;
    if(channel>=end) {finish();return;}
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
