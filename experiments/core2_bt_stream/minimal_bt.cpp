#include <Arduino.h>
#include <WiFi.h>
#include <BluetoothA2DPSource.h>
#include <esp_heap_caps.h>
#include <esp_bt.h>
static BluetoothA2DPSource a2dp;
static int32_t silence(Frame* frames,int32_t n) { memset(frames,0,n*sizeof(Frame)); return n; }
void setup() {
 Serial.begin(115200); delay(500);
 Serial.println("AWC Radio v1.0.0-beta.26-exp.12-wifi-mode");
#ifdef AWC_GIT_SHA
 Serial.println("Git: " AWC_GIT_SHA);
#endif
 Serial.printf("IDF=%s heap=%u internal=%u largest=%u controller=%d\n",ESP.getSdkVersion(),(unsigned)ESP.getFreeHeap(),(unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT),(unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT),(int)esp_bt_controller_get_status());
 static void* mp3 = heap_caps_malloc(128*1024, MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT);
 static void* pcm = heap_caps_malloc(64*1024, MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT);
 if (!mp3 || !pcm) { Serial.println("[psram] allocation failed"); return; }
 memset(mp3,0,128*1024); memset(pcm,0,64*1024);
 Serial.printf("[psram] allocated 192 KiB; internal=%u largest=%u\n",(unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT),(unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT));
 Serial.println("[wifi] enabling STA mode only");
 bool ok = WiFi.mode(WIFI_STA);
 Serial.printf("[wifi] mode result=%d internal=%u largest=%u\n",ok,(unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT),(unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT));
 a2dp.set_auto_reconnect(false);
 Serial.println("[bt] starting minimal A2DP"); Serial.flush();
 a2dp.start("VAPPEBY Portable",silence);
 Serial.println("[bt] start returned");
}
void loop(){delay(1000);}
