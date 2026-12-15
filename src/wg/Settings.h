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
}
