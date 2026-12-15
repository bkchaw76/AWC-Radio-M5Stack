#pragma once
#include <nvs.h>
#include "Profile.h"

namespace proof {
inline bool loadSettings(Settings &cfg) {
    nvs_handle_t h;
    if(nvs_open("wg01",NVS_READONLY,&h)!=ESP_OK) return false;
    size_t n=sizeof(cfg);
    esp_err_t e=nvs_get_blob(h,"peer",&cfg,&n);
    nvs_close(h);
    return e==ESP_OK && n==sizeof(cfg) && cfg.valid();
}
inline bool save(const Settings *cfg) {
    nvs_handle_t h;
    if(nvs_open("wg01",NVS_READWRITE,&h)!=ESP_OK) return false;
    esp_err_t e=cfg?nvs_set_blob(h,"peer",cfg,sizeof(*cfg)):nvs_erase_key(h,"peer");
    if(!cfg && e==ESP_ERR_NVS_NOT_FOUND) e=ESP_OK;
    bool ok=e==ESP_OK && nvs_commit(h)==ESP_OK;
    nvs_close(h);
    return ok;
}
}
