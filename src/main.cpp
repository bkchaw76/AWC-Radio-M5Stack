#include <Arduino.h>
#include <WiFi.h>
#include <Preferences.h>
#include <esp_heap_caps.h>
#include "AudioTools.h"
#include "AudioTools/Communication/AudioHttp.h"
#include "AudioTools/AudioCodecs/CodecAACHelix.h"
#include "AudioTools/Communication/A2DPStream.h"

// URLStream uses Client::connect(host, port); bound that actual socket attempt.
class BoundedWiFiClient : public WiFiClient {
 public:
  using WiFiClient::connect;
  int connect(const char* host,uint16_t port) override {
    return WiFiClient::connect(host,port,1500);
  }
  int connect(IPAddress ip,uint16_t port) override {
    return WiFiClient::connect(ip,port,1500);
  }
};
static StreamCopy* copier=nullptr;
static URLStream* urlPtr=nullptr;
static BufferedStream* bufferedPtr=nullptr;
static AACDecoderHelix* aacPtr=nullptr;
static EncodedAudioStream* decoderPtr=nullptr;
static A2DPStream* a2dpPtr=nullptr;
static bool btWasConnected=true;
static bool streamActive=false, codecStarted=false, wrapperStarted=false;
static uint32_t lastAudioMs=0,lastRetryMs=0,lastLogMs=0,bytesCopied=0;
static const char* STREAM_URL="http://192.168.8.8:8088/api/stations/Emotion%2098.3/stream?codec=aac&bitrate=128";
static const char* mediaName(esp_a2d_audio_state_t state){
 switch(state){
 case ESP_A2D_AUDIO_STATE_STARTED: return "STARTED";
 case ESP_A2D_AUDIO_STATE_STOPPED: return "STOPPED";
 case ESP_A2D_AUDIO_STATE_REMOTE_SUSPEND: return "SUSPEND";
 default: return "UNKNOWN";
 }
}
static esp_a2d_audio_state_t sampleMedia(){
 auto state=a2dpPtr->source().get_audio_state();
 static int previous=-1;
 if(previous!=static_cast<int>(state)){
   previous=static_cast<int>(state);
   Serial.printf("[%u] [A2DP] media=%s\n",(unsigned)millis(),mediaName(state));
 }
 return state;
}
static void mem(const char* stage){
 Serial.printf("[%s] internal free=%u largest=%u PSRAM free=%u largest=%u\n",stage,
 (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT),
 (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT),
 (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM),
 (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM));

}
static bool openStream(){
 streamActive=false;
 urlPtr->end();
 bufferedPtr->clear();
 if(codecStarted){aacPtr->end();codecStarted=false;}
 WiFi.setSleep(true);
 urlPtr->setPowerSave(true);
 urlPtr->setConnectionClose(true);
 uint32_t attempt=millis();
 bool opened=urlPtr->begin(STREAM_URL,"*/*");
 Serial.printf("[STREAM] Open took %u ms\n",(unsigned)(millis()-attempt));
 if(!opened){
   Serial.println("[STREAM] URL begin failed");
   urlPtr->end();
   return false;
 }
 // Initialize the wrapper once; later restart only its codec.
 bool ok=wrapperStarted ? aacPtr->begin() : decoderPtr->begin();
 if(!ok){Serial.println("[STREAM] Decoder begin failed");urlPtr->end();aacPtr->end();return false;}
 wrapperStarted=true;
 codecStarted=true;
 streamActive=true;
 lastAudioMs=millis();
 Serial.println("[STREAM] Active");
 return true;
}
void setup(){
 Serial.begin(115200);
 AudioLogger::instance().begin(Serial, AudioLogger::Warning);
 Serial.println("AudioTools AAC experiment 02.2 - AAC-LC 128kbps - Media diagnostics");

 mem("setup entry");
 Preferences p;
 p.begin("awc-radio",true);
 String ssid=p.getString("ssid",""),password=p.getString("password","");
 p.end();
 if(ssid.isEmpty()){Serial.println("No saved WiFi");return;}
 mem("before WiFi");
 WiFi.mode(WIFI_STA);
 WiFi.begin(ssid.c_str(),password.c_str());
 uint32_t start=millis();
 while(WiFi.status()!=WL_CONNECTED && millis()-start<20000)delay(200);
 if(WiFi.status()!=WL_CONNECTED){Serial.println("WiFi failed");return;}
 WiFi.setSleep(true);
 mem("WiFi connected (modem sleep enabled)");
 mem("before A2DP constructor");
 static A2DPStream a2dp;
 mem("after A2DP constructor");
 auto cfg=a2dp.defaultConfig(TX_MODE);
 cfg.name="VAPPEBY Portable";
 cfg.wait_for_connection=true;
 cfg.auto_reconnect=true;
 cfg.tx_write_timeout_ms=1000;
 mem("before URLStream constructor");
 static BoundedWiFiClient httpClient;
 httpClient.setTimeout(3);
 static URLStream url(httpClient);
 url.setTimeout(3000);
 mem("after URLStream constructor");
 static AACDecoderHelix aac;
 mem("after Helix constructor");
 static EncodedAudioStream decoder(&a2dp,&aac);
 mem("after decoder constructor");
 static BufferedStream buffered(65536,url);
 mem("after 64KiB buffer constructor");
 static StreamCopy copy(decoder,buffered);
 mem("after copier constructor");
 url.setPowerSave(true);
 mem("before A2DP begin");
 if(!a2dp.begin(cfg)){Serial.println("[A2DP] begin failed");return;}
 mem("after A2DP begin");
 WiFi.setSleep(true);
 Serial.printf("WiFi IP=%s RSSI=%d\n",WiFi.localIP().toString().c_str(),WiFi.RSSI());
 urlPtr=&url;
 bufferedPtr=&buffered;
 aacPtr=&aac;
 decoderPtr=&decoder;
 a2dpPtr=&a2dp;
 copier=&copy;
 sampleMedia();
 openStream();
 sampleMedia();
 lastRetryMs=lastLogMs=millis();
 mem("after stream begin");
}
void loop(){
 if(!a2dpPtr || !copier){delay(100);return;}
 sampleMedia();
 bool btConnected=a2dpPtr->isConnected();
 if(btConnected!=btWasConnected){
   btWasConnected=btConnected;
   Serial.printf("[A2DP] %s\n",btConnected?"Reconnected":"Disconnected");
   if(!btConnected){
     streamActive=false;
     urlPtr->end();
     bufferedPtr->clear();
     if(codecStarted){aacPtr->end();codecStarted=false;}
   }else{
     lastAudioMs=millis();
     lastRetryMs=millis()-3000;
   }
 }
 if(btConnected && streamActive){
   size_t n=copier->copy();
   sampleMedia();
   uint32_t now=millis();
   if(n){bytesCopied+=n;lastAudioMs=now;}
   if(WiFi.status()!=WL_CONNECTED || now-lastAudioMs>=5000){
     Serial.println("[RECOVERY] Stream stalled or WiFi down");
     streamActive=false;
     urlPtr->end();
     lastRetryMs=now-3000;
   }
 }else if(btConnected && millis()-lastRetryMs>=3000){
   if(WiFi.status()!=WL_CONNECTED){
     Serial.println("[RECOVERY] Reconnecting WiFi");
     WiFi.reconnect();
   }else{
     Serial.println("[RECOVERY] Reopening AAC stream");
     openStream();
   }
   lastRetryMs=millis();
 }
 auto mediaState=sampleMedia();
 uint32_t now=millis();
 if(now-lastLogMs>=5000){
   Serial.printf("[STAT] %u B/s RSSI=%d active=%d bt=%d media=%s\n",(unsigned)((uint64_t)bytesCopied*1000/(now-lastLogMs)),WiFi.RSSI(),streamActive,btConnected,mediaName(mediaState));
   lastLogMs=now;bytesCopied=0;mem("runtime");
 }
 delay(btConnected?1:100);
}
