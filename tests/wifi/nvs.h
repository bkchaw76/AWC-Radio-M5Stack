#pragma once
// Minimal in-memory NVS for migration, power-cut and readback scenarios.
#include "WifiProfiles.h"
#include "EspErrors.h"
using esp_err_t=int;
using nvs_handle_t=unsigned;
enum { NVS_READWRITE=3, NVS_READONLY=4 };
namespace mock {
static radioWifi::Profiles records[2]{};
static bool exist[2]={},fail=false,legacy=true;
static bool failOpen=false,failCommit=false,failRead=false,failErase=false;
static unsigned char account[160]={};
static size_t bytes=0;
static int indexOf(const char* key) {
  if(!key) return -1;
  if(!strcmp(key,"profiles0")) return 0;
  if(!strcmp(key,"profiles1")) return 1;
  return -1;
}
}
inline int nvs_open(const char* name,int,nvs_handle_t* h) {
  *h=!strcmp(name,"awc-radio")?1:!strcmp(name,"awc-remote")?3:2;
  return mock::failOpen && *h!=1?Failure:ESP_OK;
}
inline void nvs_close(nvs_handle_t) {}
inline int nvs_commit(nvs_handle_t) {return mock::failCommit?Failure:ESP_OK;}
inline int nvs_get_str(nvs_handle_t,const char* k,char* out,size_t*) {
  if(!mock::legacy) return ESP_ERR_NVS_NOT_FOUND;
  if(!strcmp(k,"ssid")) out[0]='X';
  else for(int i=0;i<10;++i) out[i]=char(40+i);
  return ESP_OK;
}
inline int nvs_erase_key(nvs_handle_t h,const char*) {
  if(mock::failErase) return Failure;
  if(h==3) {mock::bytes=0;return ESP_OK;}
  mock::legacy=false;
  return ESP_OK;
}
inline int nvs_get_blob(nvs_handle_t h,const char* key,void* dst,size_t* n) {
  if(mock::failRead) return Failure;
  if(h==3) {
    if(!key || strcmp(key,"account") || !mock::bytes) return ESP_ERR_NVS_NOT_FOUND;
    if(dst && *n<mock::bytes) return ESP_ERR_NVS_INVALID_LENGTH;
    if(dst) memcpy(dst,mock::account,mock::bytes);
    *n=mock::bytes;
    return ESP_OK;
  }
  int index=mock::indexOf(key);
  if(index<0) return ESP_ERR_NVS_NOT_FOUND;
  if(!mock::exist[index]) return ESP_ERR_NVS_NOT_FOUND;
  memcpy(dst,&mock::records[index],*n);
  return ESP_OK;
}
inline int nvs_set_blob(nvs_handle_t h,const char* key,const void* data,size_t n) {
  if(mock::fail) return Failure;
  if(h==3) {
    if(!key || strcmp(key,"account") || n>sizeof(mock::account)) return Failure;
    memcpy(mock::account,data,n);mock::bytes=n;return ESP_OK;
  }
  int index=mock::indexOf(key);
  if(index<0) return Failure;
  mock::exist[index]=true;
  memcpy(&mock::records[index],data,n);
  return ESP_OK;
}
