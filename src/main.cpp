#include <Arduino.h>
#include <WiFi.h>
#include <Wire.h>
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
static BoundedWiFiClient* httpClientPtr=nullptr;
static uint32_t recoveries=0;
static uint32_t btLosses=0,btRestarts=0,btDownSince=0,maxCopyMs=0,microStalls=0;
static bool btRestartAttempted=false;
static constexpr uint32_t DEAD_SOCKET_DEBOUNCE_MS=500;
static uint32_t deadSocketSinceMs=0;
static bool deadSocketPending=false;
static StreamCopy* copier=nullptr;
static URLStream* urlPtr=nullptr;
static BufferedStream* bufferedPtr=nullptr;
static AACDecoderHelix* aacPtr=nullptr;
static EncodedAudioStream* decoderPtr=nullptr;
static A2DPStream* a2dpPtr=nullptr;
static int volumePercent=100;
static int heldButton=-1;
static uint32_t holdStart=0,lastVolumeStep=0,lastTouchPoll=0;
static bool touchGesture=false;
// Core2 FT6336U: internal I2C, raw touch coordinates including bottom buttons.
static int readVolumeButton(){
 Wire.beginTransmission(0x38);
 Wire.write(0x02);
 if(Wire.endTransmission(false)!=0) return -2;
 if(Wire.requestFrom((uint8_t)0x38,(uint8_t)5)!=5) return -2;
 int count=Wire.read()&0x0f;
 int xh=Wire.read(),xl=Wire.read(),yh=Wire.read(),yl=Wire.read();
 if(count==0) return -1;
 if(count!=1) return 0;
 int x=((xh&15)<<8)|xl, y=((yh&15)<<8)|yl;
 if(y<240 || y>=280 || x>=320) return 0;
 return x<107?1:(x>=214?3:0);
}
static void serviceVolume(){
 uint32_t now=millis();
 if(now-lastTouchPoll<20) return;
 lastTouchPoll=now;
 int button=readVolumeButton();
 if(button==-1){touchGesture=false;heldButton=-1;return;}
 if(button==-2){heldButton=-1;return;}
 if(!touchGesture){
   touchGesture=true;heldButton=button;holdStart=now;lastVolumeStep=now;
 }
 if(button!=heldButton){heldButton=-1;return;}
 if((button!=1 && button!=3)||now-holdStart<500||now-lastVolumeStep<200) return;
 lastVolumeStep=now;
 int next=constrain(volumePercent+(button==1?-5:5),0,100);
 if(next!=volumePercent){
   volumePercent=next;
   a2dpPtr->setVolume(volumePercent/100.0f);
   Serial.printf("[VOLUME] %d%%\n",volumePercent);
 }
}
struct MediaSnapshot {
 esp_a2d_audio_state_t state;
 uint32_t tsMs;
 uint32_t sequence;
};
static portMUX_TYPE mediaMux=portMUX_INITIALIZER_UNLOCKED;
static MediaSnapshot media={ESP_A2D_AUDIO_STATE_STOPPED,0,0};
static void onA2dpAudioState(esp_a2d_audio_state_t state,void*){
 uint32_t now=millis();
 portENTER_CRITICAL(&mediaMux);
 media.state=state;media.tsMs=now;++media.sequence;
 portEXIT_CRITICAL(&mediaMux);
}
static MediaSnapshot readMedia(){
 portENTER_CRITICAL(&mediaMux);
 MediaSnapshot snap=media;
 portEXIT_CRITICAL(&mediaMux);
 return snap;
}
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
 auto snap=readMedia();
 static uint32_t previous=UINT32_MAX;
 if(previous!=snap.sequence){
   previous=snap.sequence;
   Serial.printf("[%u] [A2DP] media=%s event=%u observed=%u\n",(unsigned)snap.tsMs,mediaName(snap.state),(unsigned)snap.sequence,(unsigned)millis());
 }
 return snap.state;
}
static void mem(const char* stage){
 Serial.printf("[%s] internal free=%u int_min=%u largest=%u PSRAM free=%u largest=%u\n",stage,
 (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT),
 (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT),
 (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT),
 (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM),
 (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM));

}
static bool openStream(){
 deadSocketPending=false;
 deadSocketSinceMs=0;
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
 Serial.println("AudioTools AAC experiment 02.8.1 - AAC-LC 128kbps - 32KiB PCM");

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
 cfg.tx_write_timeout_ms=1000; cfg.buffer_size=32768;
 mem("before URLStream constructor");
 static BoundedWiFiClient httpClient;
 httpClientPtr=&httpClient;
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
 a2dp.source().set_on_audio_state_changed(onA2dpAudioState,nullptr);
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
 a2dpPtr->setVolume(volumePercent/100.0f);
 Wire.begin(21,22,100000);
 Wire.setTimeOut(20);
 Serial.println("[VOLUME] 100% - hold A/C to adjust");
 copier=&copy;
 sampleMedia();
 if(a2dpPtr->isConnected())openStream();
 sampleMedia();
 lastRetryMs=lastLogMs=millis();
 mem("after stream begin");
}
void loop(){
 if(!a2dpPtr || !copier){delay(100);return;}
 serviceVolume();
 sampleMedia();
 bool btConnected=a2dpPtr->isConnected();
 if(btConnected!=btWasConnected){
   btWasConnected=btConnected;
   Serial.printf("[A2DP] %s\n",btConnected?"Reconnected":"Disconnected");
   if(!btConnected){
     ++btLosses;btDownSince=millis();btRestartAttempted=false;
     deadSocketPending=false;
     streamActive=false;
     urlPtr->end();
     bufferedPtr->clear();
     if(codecStarted){aacPtr->end();codecStarted=false;}
   }else{
     btRestartAttempted=false;
     lastAudioMs=millis();
     lastRetryMs=millis()-3000;
   }
 }
 if(!btConnected && !btRestartAttempted && millis()-btDownSince>=30000){
   btRestartAttempted=true;
   ++btRestarts;
   Serial.printf("[BT RECOVERY] profile/controller restart attempt=%u\n",(unsigned)btRestarts);
   mem("before BT restart");
   auto &source=a2dpPtr->source();
   esp_bd_addr_t peer;
   memcpy(peer,*source.get_last_peer_address(),sizeof(peer));
   source.end(false);
   a2dpPtr->clear();
   source.set_reset_ble(false);
   source.set_auto_reconnect(peer);
   auto cfg=a2dpPtr->defaultConfig(TX_MODE);
   cfg.name="VAPPEBY Portable";cfg.wait_for_connection=false;cfg.auto_reconnect=true;cfg.tx_write_timeout_ms=1000; cfg.buffer_size=32768;
   bool ok=a2dpPtr->begin(cfg);
   Serial.printf("[BT RECOVERY] begin returned=%d\n",ok);
   mem("after BT restart");
 }
 if(btConnected && streamActive){
   uint32_t copyStart=millis();
   size_t n=copier->copy();
   uint32_t copyMs=millis()-copyStart;
   if(copyMs>maxCopyMs)maxCopyMs=copyMs;
   if(copyMs>=200 && readMedia().state==ESP_A2D_AUDIO_STATE_STARTED){
     ++microStalls;
     Serial.printf("[STALL] copy_ms=%u bytes=%u RSSI=%d uptime=%u\n",(unsigned)copyMs,(unsigned)n,WiFi.RSSI(),(unsigned)millis());
   }
   serviceVolume();
   sampleMedia();
   uint32_t now=millis();
   if(n){bytesCopied+=n;lastAudioMs=now;deadSocketPending=false;}
   auto wifi=WiFi.status();
   const char* reason=nullptr;
   int tcp=-1,avail=-1;
   uint32_t deadMs=0;
   if(wifi!=WL_CONNECTED){
     reason="wifi_down";
   }else if(!n){
     tcp=httpClientPtr->connected();
     avail=bufferedPtr->available();
     if(!tcp && avail==0){
       if(!deadSocketPending){deadSocketPending=true;deadSocketSinceMs=now;}
       deadMs=now-deadSocketSinceMs;
       if(deadMs>=DEAD_SOCKET_DEBOUNCE_MS)reason="dead_socket";
     }else{
       deadSocketPending=false;
     }
     if(!reason && !deadSocketPending && now-lastAudioMs>=5000)reason="copy_timeout";
   }
   if(reason){
     if(tcp<0)tcp=httpClientPtr->connected();
     if(avail<0)avail=bufferedPtr->available();
     Serial.printf("[RECOVERY] reason=%s wifi=%d tcp=%d avail=%d idle_ms=%u dead_ms=%u media=%s count=%u uptime=%u\n",
       reason,(int)wifi,tcp,avail,(unsigned)(now-lastAudioMs),(unsigned)deadMs,
       mediaName(readMedia().state),(unsigned)++recoveries,(unsigned)now);
     streamActive=false;
     deadSocketPending=false;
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
   Serial.printf("[STAT] %u B/s RSSI=%d active=%d bt=%d media=%s recoveries=%u uptime=%u\n",(unsigned)((uint64_t)bytesCopied*1000/(now-lastLogMs)),WiFi.RSSI(),streamActive,btConnected,mediaName(mediaState),(unsigned)recoveries,(unsigned)now);
   Serial.printf("[BT STAT] losses=%u restarts=%u max_copy_ms=%u slow_copies=%u\n",(unsigned)btLosses,(unsigned)btRestarts,(unsigned)maxCopyMs,(unsigned)microStalls);
   auto pcm=audio_tools::awc_pcm_snapshot();
   Serial.printf("[PCM] fill=%u/%u min=%d calls=%u underruns=%u missing_bytes=%u max_gap_ms=%u max_read_ms=%u short_writes=%u dropped_bytes=%u\n",(unsigned)a2dpPtr->buffer().available(),(unsigned)a2dpPtr->buffer().size(),pcm.calls?(int)pcm.min_fill:-1,(unsigned)pcm.calls,(unsigned)pcm.underruns,(unsigned)pcm.missing,(unsigned)pcm.max_gap,(unsigned)pcm.max_read,(unsigned)pcm.short_writes,(unsigned)pcm.dropped);
   maxCopyMs=0;lastLogMs=now;bytesCopied=0;mem("runtime");
 }
 delay(btConnected?1:100);
}
