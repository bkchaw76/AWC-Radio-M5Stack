#pragma once
#include "RemoteAccess.h"
#include <nvs.h>

namespace remote {
// A single atomic NVS blob keeps the pair together. No older fallback slot
// from which a cleared account could accidentally be recovered.
class Store {
  struct Record {
    uint32_t version;
    Credentials pair;
    uint8_t reserved[2];
  };
  static esp_err_t read(nvs_handle_t h,Record& record) {
    size_t n=sizeof(record);
    auto rc=nvs_get_blob(h,"account",&record,&n);
    if(rc==ESP_OK && (n!=sizeof(record) || record.version!=1 || !record.pair.valid()))
      return ESP_ERR_NVS_INVALID_LENGTH;
    return rc;
  }
 public:
  static bool load(Credentials& out) {
    out.clear();
    nvs_handle_t h;
    auto rc=nvs_open("awc-remote",NVS_READONLY,&h);
    if(rc!=ESP_OK) return rc==ESP_ERR_NVS_NOT_FOUND;
    Record record{};
    rc=read(h,record);
    nvs_close(h);
    if(rc==ESP_OK) out=record.pair;
    radioWifi::wipe(&record,sizeof(record));
    return rc==ESP_OK || rc==ESP_ERR_NVS_NOT_FOUND;
  }
  static bool save(const Editor& editor) {
    if(!editor.verified || !editor.draft.valid()) return false;
    nvs_handle_t h;
    if(nvs_open("awc-remote",NVS_READWRITE,&h)!=ESP_OK) return false;
    Record record{};
    auto rc=read(h,record);
    bool ok=rc==ESP_OK && record.pair.same(editor.draft);
    if(!ok && (rc==ESP_OK || rc==ESP_ERR_NVS_NOT_FOUND)) {
      record.version=1;
      record.pair=editor.draft;
      ok=nvs_set_blob(h,"account",&record,sizeof(record))==ESP_OK &&
         nvs_commit(h)==ESP_OK;
      radioWifi::wipe(&record,sizeof(record));
      ok=ok && read(h,record)==ESP_OK && record.pair.same(editor.draft);
    }
    nvs_close(h);
    radioWifi::wipe(&record,sizeof(record));
    return ok;
  }
  static bool clear() {
    nvs_handle_t h;
    if(nvs_open("awc-remote",NVS_READWRITE,&h)!=ESP_OK) return false;
    auto rc=nvs_erase_key(h,"account");
    size_t n=0;
    const bool ok=(rc==ESP_ERR_NVS_NOT_FOUND || (rc==ESP_OK && nvs_commit(h)==ESP_OK)) &&
                  nvs_get_blob(h,"account",nullptr,&n)==ESP_ERR_NVS_NOT_FOUND;
    nvs_close(h);
    return ok;
  }
};
}
