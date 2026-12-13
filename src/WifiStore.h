#pragma once
#include "WifiProfiles.h"
#include <nvs.h>

namespace radioWifi {
// Lives entirely in the verified PSRAM manager. Treat an unreadable store
// differently from a fresh device. Never erase the shared NVS partition.
struct Store {
  Profiles current{}, edit{};
  int active=-1;
  bool writable=false,legacySecured=false;
  char legacyName[33]={};

  static const char* slot(int i) { return i?"profiles1":"profiles0"; }
  static esp_err_t read(nvs_handle_t h,int i,Profiles& out) {
    size_t n=sizeof(out);
    const esp_err_t e=nvs_get_blob(h,slot(i),&out,&n);
    if(e!=ESP_OK || n!=sizeof(out)) wipe(&out,sizeof(out));
    return e;
  }
  static bool eraseKey(nvs_handle_t h,const char* name) {
    const auto e=nvs_erase_key(h,name);
    return e==ESP_OK || e==ESP_ERR_NVS_NOT_FOUND;
  }
  bool cleanupLegacy() {
    if(!current.eraseLegacy) return true;
    nvs_handle_t h;
    if(nvs_open("awc-radio",NVS_READWRITE,&h)!=ESP_OK) return false;
    bool ok=eraseKey(h,"ssid") && eraseKey(h,"password") && nvs_commit(h)==ESP_OK;
    nvs_close(h);
    if(ok) legacyName[0]=0;
    return ok;
  }
  bool commit() {
    if(!writable) {wipe(&edit,sizeof(edit));return false;}
    nvs_handle_t h;
    if(nvs_open("awc-wifi",NVS_READWRITE,&h)!=ESP_OK) {wipe(&edit,sizeof(edit));return false;}
    const int next=active==0?1:0;
    edit.sequence=current.sequence+1;
    edit.checksum=edit.digest();
    const uint32_t wanted=edit.checksum;
    const bool written=edit.valid() && nvs_set_blob(h,slot(next),&edit,sizeof(edit))==ESP_OK;
    bool ok=written &&
            nvs_commit(h)==ESP_OK && read(h,next,edit)==ESP_OK &&
            edit.valid() && edit.checksum==wanted;
    nvs_close(h);
    if(ok) {current=edit; active=next;}
    // A failed commit/readback may already have installed a newer blob.
    // Do not make another edit from stale RAM until storage is reconciled.
    else if(written) writable=false;
    wipe(&edit,sizeof(edit));
    return ok;
  }
  bool load() {
    writable=false;
    active=-1;
    legacyName[0]=0;
    current.init();
    Profile old{};
    nvs_handle_t h;
    auto e=nvs_open("awc-radio",NVS_READONLY,&h);
    bool legacyOK=e==ESP_ERR_NVS_NOT_FOUND;
    if(e==ESP_OK) {
      size_t n=sizeof(old.ssid);
      e=nvs_get_str(h,"ssid",old.ssid,&n);
      legacyOK=e==ESP_ERR_NVS_NOT_FOUND;
      if(e==ESP_OK) {
        memcpy(legacyName,old.ssid,sizeof(legacyName));
        n=sizeof(old.key);
        e=nvs_get_str(h,"password",old.key,&n);
        legacyOK=e==ESP_OK || e==ESP_ERR_NVS_NOT_FOUND;
      }
      nvs_close(h);
    }
    legacySecured=old.key[0]!=0;
    if(nvs_open("awc-wifi",NVS_READWRITE,&h)!=ESP_OK) {
      // An inaccessible namespace can hide a committed forget marker.
      wipe(&old,sizeof(old));
      return false;
    }
    const auto a=read(h,0,current), b=read(h,1,edit);
    nvs_close(h);
    if((a!=ESP_OK && a!=ESP_ERR_NVS_NOT_FOUND) ||
       (b!=ESP_OK && b!=ESP_ERR_NVS_NOT_FOUND)) {
      // The unreadable slot might be newer than the readable one.
      current.init();
      wipe(&edit,sizeof(edit));
      wipe(&old,sizeof(old));
      return false;
    }
    active=newest(current,edit);
    if(active==1) current=edit;
    wipe(&edit,sizeof(edit));
    if(active>=0) {
      wipe(&old,sizeof(old));
      writable=true;
      if(!current.eraseLegacy) return true;
      if(!cleanupLegacy()) {writable=false;return false;}
      edit=current;
      edit.eraseLegacy=0;
      return commit();
    }
    current.init();
    // Even an empty committed list is a migration marker.
    writable=a==ESP_ERR_NVS_NOT_FOUND && b==ESP_ERR_NVS_NOT_FOUND && legacyOK;
    if(writable) current.import(old);
    wipe(&old,sizeof(old));
    edit=current;
    return commit();
  }
  bool save(int index,const Profile& p) {
    if(!writable || index<0 || index>=slots) return false;
    if(current.last==index && !memcmp(&current.list[index],&p,sizeof(p))) return active>=0;
    edit=current;
    edit.list[index]=p;
    edit.last=index;
    return commit();
  }
  bool forget(int i) {
    edit=current;
    edit.forget(i,!strcmp(legacyName,current.list[i].ssid) &&
                   legacySecured==(current.list[i].security!=Security::Open));
    if(!commit()) {
      // A readback error cannot prove that deletion failed. Never let
      // automatic fallback reuse the uncertain profile in this session.
      if(!writable) current.forget(i,false);
      return false;
    }
    // Make the older generation forget the secret too. The committed
    // tombstone retries interrupted legacy cleanup at the next boot.
    bool ok=cleanupLegacy();
    edit=current;
    if(ok) edit.eraseLegacy=0;
    const bool mirrored=commit();
    if(!mirrored || !ok) writable=false;
    return mirrored && ok;
  }
};
}
