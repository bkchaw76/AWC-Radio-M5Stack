#pragma once
// Minimal in-memory NVS for migration, power-cut and readback scenarios.
#include "WifiProfiles.h"
using esp_err_t=int;
using nvs_handle_t=unsigned;
enum { ESP_OK,ESP_ERR_NVS_NOT_FOUND,Failure,NVS_READWRITE,NVS_READONLY };
namespace mock {
static radioWifi::Profiles records[2]{};
static bool exist[2]={},fail=false,legacy=true;
static bool failOpen=false,failCommit=false,failRead=false,failErase=false;
static int indexOf(const char* key) {return key[8]-'0';}
}
inline int nvs_open(const char* name,int,nvs_handle_t* h) {
  *h=!strcmp(name,"awc-radio")?1:2;
  return mock::failOpen && *h==2?Failure:ESP_OK;
}
inline void nvs_close(nvs_handle_t) {}
inline int nvs_commit(nvs_handle_t) {return mock::failCommit?Failure:ESP_OK;}
inline int nvs_get_str(nvs_handle_t,const char* k,char* out,size_t*) {
  if(!mock::legacy) return ESP_ERR_NVS_NOT_FOUND;
  if(!strcmp(k,"ssid")) out[0]='X';
  else for(int i=0;i<10;++i) out[i]=char(40+i);
  return ESP_OK;
}
inline int nvs_erase_key(nvs_handle_t,const char*) {
  if(mock::failErase) return Failure;
  mock::legacy=false;
  return ESP_OK;
}
inline int nvs_get_blob(nvs_handle_t,const char* key,void* dst,size_t* n) {
  int index=mock::indexOf(key);
  if(mock::failRead) return Failure;
  if(!mock::exist[index]) return ESP_ERR_NVS_NOT_FOUND;
  memcpy(dst,&mock::records[index],*n);
  return ESP_OK;
}
inline int nvs_set_blob(nvs_handle_t,const char* key,const void* data,size_t n) {
  if(mock::fail) return Failure;
  int index=mock::indexOf(key);
  mock::exist[index]=true;
  memcpy(&mock::records[index],data,n);
  return ESP_OK;
}
