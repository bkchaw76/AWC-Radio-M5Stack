#include <Arduino.h>
#include <atomic>
#include <soc/soc_memory_layout.h>
#include <WiFi.h>
#include <Wire.h>
#include <ArduinoJson.h>
#include <Preferences.h>
#include <esp_heap_caps.h>
#include "AudioTools.h"
#include "AudioTools/Communication/AudioHttp.h"
#include "AudioTools/AudioCodecs/CodecAACHelix.h"
#include "AudioTools/Communication/A2DPStream.h"

// URLStream uses Client::connect(host, port); bound that actual socket attempt.
class BoundedWiFiClient : public WiFiClient {
 public:
  int connect(const char* host,uint16_t port) override { Serial.println("[TCP] host/2"); return connect(host,port,1500); }
  int connect(IPAddress ip,uint16_t port) override { Serial.println("[TCP] ip/2"); return connect(ip,port,1500); }
  int connect(const char* host,uint16_t port,int32_t timeout) override {
    stop();
    int32_t t=(timeout>0 && timeout<1500)?timeout:1500;
    IPAddress ip;
    Serial.printf("[TCP] host/3 timeout=%ld\n",(long)t);
    uint32_t started=millis();
    int result=ip.fromString(host)?WiFiClient::connect(ip,port,t):WiFiClient::connect(host,port,t);
    Serial.printf("[TCP] host/3 duration_ms=%u result=%d\n",(unsigned)(millis()-started),result);
    return result;
  }
  int connect(IPAddress ip,uint16_t port,int32_t timeout) override {
    stop();
    int32_t t=(timeout>0 && timeout<1500)?timeout:1500;
    Serial.printf("[TCP] ip/3 timeout=%ld\n",(long)t);
    uint32_t started=millis();
    int result=WiFiClient::connect(ip,port,t);
    Serial.printf("[TCP] ip/3 duration_ms=%u result=%d\n",(unsigned)(millis()-started),result);
    return result;
  }
};
static BoundedWiFiClient* httpClientPtr=nullptr;
static uint32_t recoveries=0;
static uint32_t btLosses=0,btRestarts=0,btDownSince=0,maxCopyMs=0,microStalls=0;
static bool btRestartAttempted=false;
static constexpr uint32_t DEAD_SOCKET_DEBOUNCE_MS=500;
static uint32_t deadSocketSinceMs=0;
static bool deadSocketPending=false;
static bool ready=false;
static URLStream* urlPtr=nullptr;

static AACDecoderHelix* aacPtr=nullptr;
static EncodedAudioStream* decoderPtr=nullptr;
static A2DPStream* a2dpPtr=nullptr;
static int volumePercent=100;
static int heldButton=-1;
static uint32_t holdStart=0,lastVolumeStep=0,lastTouchPoll=0;
static bool touchGesture=false;
static uint32_t touchRetryAt=0;
static constexpr unsigned MAX_STATIONS=128;
static char (*stationUrls)[512]=nullptr;
static unsigned stationCount=0;
static std::atomic<unsigned> requestedStation{0};
static const char* DEFAULT_URL="http://192.168.8.8:8088/api/stations/Emotion%2098.3/stream?codec=aac&bitrate=128";
static void loadStationCatalog(){
 stationUrls=(char (*)[512])heap_caps_malloc(MAX_STATIONS*512,MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT);
 if(!stationUrls)return;
 BoundedWiFiClient client;
 URLStream catalog(client);
 catalog.setPowerSave(true);catalog.setConnectionClose(true);catalog.setTimeout(3000);
 if(catalog.begin("http://192.168.8.8:8088/api/stations","application/json")){
   JsonDocument doc;
   if(!deserializeJson(doc,catalog)){
     for(JsonObject item:doc.as<JsonArray>()){
       const char* name=item["name"];
       if(!name || !*name || stationCount>=MAX_STATIONS)continue;
       String url="http://192.168.8.8:8088/api/stations/";
       for(const unsigned char* p=(const unsigned char*)name;*p;++p){
         unsigned char c=*p;
         if((c>='a'&&c<='z')||(c>='A'&&c<='Z')||(c>='0'&&c<='9')||c=='-'||c=='_'||c=='.'||c=='~')url+=(char)c;
         else {char hex[4];snprintf(hex,sizeof(hex),"%%%02X",(unsigned)c);url+=hex;}
       }
       url+="/stream?codec=aac&bitrate=128";
       if(url.length()>=512)continue;
       if(strcmp(name,"Emotion 98.3")==0)requestedStation=stationCount;
       strlcpy(stationUrls[stationCount++],url.c_str(),512);
     }
   }
 }
 catalog.end();client.stop();
 Serial.printf("[STATIONS] loaded=%u\n",stationCount);
}
static void changeStation(int delta){
 if(stationCount<2){Serial.println("[STATIONS] catalog unavailable");return;}
 unsigned next=(requestedStation.load()+stationCount+delta)%stationCount;
 requestedStation.store(next);
 Serial.printf("[STATION] %u/%u %s\n",next+1,stationCount,stationUrls[next]);
}
static int readPmic(uint8_t reg){
 Wire.beginTransmission(0x34);Wire.write(reg);
 if(Wire.endTransmission(false)!=0 || Wire.requestFrom((uint8_t)0x34,(uint8_t)1)!=1)return -1;
 return Wire.read();
}
static void screenOff(){
 // Original Core2 AXP192: LDO3 powers the LCD backlight. Preserve other rails.
 if(readPmic(0x03)!=0x03){Serial.println("[LCD] unsupported PMIC; backlight unchanged");return;}
 int value=readPmic(0x12);
 if(value<0)return;
 Wire.beginTransmission(0x34);Wire.write(0x12);Wire.write((uint8_t)(value & ~0x08));
 Serial.printf("[LCD] backlight off result=%d\n",Wire.endTransmission());
}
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
 if((int32_t)(now-touchRetryAt)<0 || now-lastTouchPoll<20) return;
 lastTouchPoll=now;
 int button=readVolumeButton();
 if(button==-1){if(touchGesture && (heldButton==1 || heldButton==3) && now-holdStart>=30 && now-holdStart<500)changeStation(heldButton==1?-1:1);touchGesture=false;heldButton=-1;return;}
 if(button==-2){heldButton=-1;touchGesture=false;touchRetryAt=now+1000;return;}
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
// Single producer HTTP task, single consumer decoder. One pending session
// boundary at a time; reconnect can open before old compressed data drains.
static constexpr uint32_t NET_CAP=65536;
static constexpr uint32_t RECOVERY_PREFILL=32768;
static bool recoveryPrefill=false; // decoder task only
static uint8_t* netData=nullptr;
static std::atomic<uint32_t> nh{0},nt{0},netBytes{0},netRecoveries{0},boundaryAt{0},stackFree{0};
static std::atomic<bool> netWanted{false},netOnline{false},boundary{false},stationBoundary{false};
static uint32_t netFill(){return nh.load(std::memory_order_acquire)-nt.load(std::memory_order_acquire);}
static void networkTask(void*){
 uint8_t chunk[1024];
 bool opened=false,deadPending=false;
 uint32_t last=0,deadSince=0,retry=0,attempts=0;
 uint32_t lastWifiReconnect=millis()-10000;
 unsigned currentStation=requestedStation.load();
 for(;;){
   uint32_t now=millis();
   if(!netWanted.load()){
     if(opened){
       urlPtr->end();httpClientPtr->stop();opened=false;netOnline=false;
       // If an earlier boundary is pending, no new data has been published.
       if(!boundary.load()){boundaryAt=nh.load();boundary=true;}
     }
     delay(20);continue;
   }
   if(currentStation!=requestedStation.load() && !boundary.load()){
     if(opened){urlPtr->end();httpClientPtr->stop();}
     opened=false;netOnline=false;currentStation=requestedStation.load();
     boundaryAt=nh.load();stationBoundary=true;boundary.store(true,std::memory_order_release);retry=millis()-500;
   }
   if(!opened){
     if(now-retry<500){delay(10);continue;}
     if(WiFi.status()!=WL_CONNECTED){
       if(now-lastWifiReconnect>=10000){
         Serial.println("[NET] WiFi reconnect (10s cooldown)");
         WiFi.reconnect();
         lastWifiReconnect=millis();
       }
       delay(200);continue;
     }
     uint32_t started=millis();
     Serial.printf("[NET] attempt=%u start=%u\n",(unsigned)++attempts,(unsigned)started);
     mem("before HTTP open");
     opened=urlPtr->begin(stationCount?stationUrls[currentStation]:DEFAULT_URL,"*/*");
     stackFree=uxTaskGetStackHighWaterMark(nullptr);
     Serial.printf("[NET] attempt=%u duration_ms=%u result=%d stack_free=%u\n",(unsigned)attempts,(unsigned)(millis()-started),opened,(unsigned)stackFree.load());
     mem("after HTTP open");
     netOnline=opened;last=retry=millis();deadPending=false;
     Serial.printf("[NET] open=%d\n",opened);
     if(!opened){
       urlPtr->end();httpClientPtr->stop();
       mem("after HTTP cleanup");
       delay(3000);
     }
     continue;
   }
   // Wait for decoder reset before publishing bytes of the next session.
   // Opening the connection itself overlaps draining the old session.
   uint32_t h=nh.load(std::memory_order_relaxed),free=NET_CAP-(h-nt.load(std::memory_order_acquire));
   if(boundary.load() || free<sizeof(chunk)){last=now;deadPending=false;delay(5);continue;}
   int avail=urlPtr->available();
   size_t n=avail>0?urlPtr->readBytes(chunk,min((size_t)avail,sizeof(chunk))):0;
   now=millis();
   if(n){
     uint32_t pos=h&(NET_CAP-1),first=min((uint32_t)n,NET_CAP-pos);
     memcpy(netData+pos,chunk,first);memcpy(netData,chunk+first,n-first);
     nh.store(h+n,std::memory_order_release);netBytes.fetch_add(n);last=now;deadPending=false;
   }
   bool dead=!n && !httpClientPtr->connected() && avail<=0;
   if(dead){if(!deadPending){deadPending=true;deadSince=now;}}
   else deadPending=false;
   if((deadPending && now-deadSince>=500)||now-last>=5000||WiFi.status()!=WL_CONNECTED){
     Serial.printf("[NET RECOVERY] dead=%d idle=%u fill=%u\n",dead,(unsigned)(now-last),(unsigned)netFill());
     urlPtr->end();httpClientPtr->stop();opened=false;netOnline=false;netRecoveries.fetch_add(1);
     boundaryAt=nh.load();boundary=true;retry=millis()-500;
   }
   stackFree=uxTaskGetStackHighWaterMark(nullptr);
   delay(n?1:5);
 }
}
static bool resetCodec(){
 if(codecStarted){aacPtr->end();codecStarted=false;}
 bool ok=wrapperStarted?aacPtr->begin():decoderPtr->begin();
 wrapperStarted=wrapperStarted||ok;codecStarted=ok;return ok;
}
void setup(){
 Serial.begin(115200);
 AudioLogger::instance().begin(Serial, AudioLogger::Warning);
 Serial.println("AudioTools AAC experiment 02.8.12.1 - AAC-LC 128kbps - screen off and station controls");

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
 loadStationCatalog();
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
 httpClientPtr=&httpClient;
 httpClient.setTimeout(3);
 static URLStream url(httpClient);
 url.setTimeout(3000);
 mem("after URLStream constructor");
 static AACDecoderHelix aac;
 mem("after Helix constructor");
 static EncodedAudioStream decoder(&a2dp,&aac);
 mem("after decoder constructor");
 netData=(uint8_t*)heap_caps_malloc(NET_CAP,MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT);
 if(!netData || !esp_ptr_external_ram(netData)){Serial.println("[NET] PSRAM allocation failed");return;}
 Serial.println("[NET] PSRAM verified: 65536 bytes");
 url.setPowerSave(true);
 url.setConnectionClose(true);
 a2dp.source().set_on_audio_state_changed(onA2dpAudioState,nullptr);
 mem("before A2DP begin");
 if(!a2dp.begin(cfg)){Serial.println("[A2DP] begin failed");return;}
 mem("after A2DP begin");
 WiFi.setSleep(true);
 Serial.printf("WiFi IP=%s RSSI=%d\n",WiFi.localIP().toString().c_str(),WiFi.RSSI());
 urlPtr=&url;
 aacPtr=&aac;
 decoderPtr=&decoder;
 a2dpPtr=&a2dp;
 a2dpPtr->setVolume(volumePercent/100.0f);
 Wire.begin(21,22,100000);
 Wire.setTimeOut(20);
 screenOff();
 Serial.println("[VOLUME] 100% - hold A/C to adjust");
 if(!resetCodec()){Serial.println("[AAC] decoder init failed");return;}
 if(xTaskCreatePinnedToCore(networkTask,"awc-http",4096,nullptr,1,nullptr,0)!=pdPASS){Serial.println("[NET] task creation failed");return;}
 ready=true;netWanted=true;
 lastLogMs=millis();
 mem("after network task");
}
void loop(){
 if(!ready){delay(100);return;}
 serviceVolume();
 sampleMedia();
 bool btConnected=a2dpPtr->isConnected();
 if(btConnected!=btWasConnected){
   btWasConnected=btConnected;
   Serial.printf("[A2DP] %s\n",btConnected?"Reconnected":"Disconnected");
   if(!btConnected){
     ++btLosses;btDownSince=millis();btRestartAttempted=false;
     netWanted=false;
     a2dpPtr->clear();
   }else{
     btRestartAttempted=false;
     netWanted=true;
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
   cfg.name="VAPPEBY Portable";cfg.wait_for_connection=false;cfg.auto_reconnect=true;cfg.tx_write_timeout_ms=1000;
   bool ok=a2dpPtr->begin(cfg);
   Serial.printf("[BT RECOVERY] begin returned=%d\n",ok);
   mem("after BT restart");
 }
 if(boundary.load() && (!btConnected || stationBoundary.load() || nt.load()==boundaryAt.load())){
   if(stationBoundary.load()){nt.store(boundaryAt.load(),std::memory_order_release);a2dpPtr->clear();}
   if(!btConnected)nt.store(boundaryAt.load(),std::memory_order_release);
   if(resetCodec()){
     stationBoundary=false;
     recoveryPrefill=true;
     Serial.println("[BUFFER] Waiting for 32768 bytes after recovery");
     boundary.store(false,std::memory_order_release);
   }
 }
 // Drain an old session even if it ended before reaching the prefill target.
 if(recoveryPrefill && !boundary.load() && netOnline.load() && netFill()>=RECOVERY_PREFILL){
   recoveryPrefill=false;
   Serial.printf("[BUFFER] Ready: %u bytes\n",(unsigned)netFill());
 }
 if(btConnected && codecStarted && (!recoveryPrefill || boundary.load())){
   uint32_t t=nt.load(std::memory_order_relaxed);
   uint32_t available=nh.load(std::memory_order_acquire)-t;
   if(available){
     uint8_t chunk[384];
     uint32_t n=min(available,(uint32_t)sizeof(chunk));
     uint32_t pos=t&(NET_CAP-1),first=min(n,NET_CAP-pos);
     memcpy(chunk,netData+pos,first);memcpy(chunk+first,netData,n-first);
     uint32_t start=millis();
     decoderPtr->write(chunk,n);
     nt.store(t+n,std::memory_order_release);bytesCopied+=n;
     uint32_t elapsed=millis()-start;
     if(elapsed>maxCopyMs)maxCopyMs=elapsed;
     if(elapsed>=200 && readMedia().state==ESP_A2D_AUDIO_STATE_STARTED)++microStalls;
   }
 }
 streamActive=netOnline.load();recoveries=netRecoveries.load();
 auto mediaState=sampleMedia();
 uint32_t now=millis();
 if(now-lastLogMs>=5000){
   Serial.printf("[STAT] %u B/s RSSI=%d active=%d bt=%d media=%s recoveries=%u uptime=%u\n",(unsigned)((uint64_t)bytesCopied*1000/(now-lastLogMs)),WiFi.RSSI(),streamActive,btConnected,mediaName(mediaState),(unsigned)recoveries,(unsigned)now);
   Serial.printf("[NET] rx=%u B/s fill=%u/%u boundary=%d stack_free=%u\n",(unsigned)((uint64_t)netBytes.exchange(0)*1000/(now-lastLogMs)),(unsigned)netFill(),(unsigned)NET_CAP,(int)boundary.load(),(unsigned)stackFree.load());
   Serial.printf("[BT STAT] losses=%u restarts=%u max_copy_ms=%u slow_copies=%u\n",(unsigned)btLosses,(unsigned)btRestarts,(unsigned)maxCopyMs,(unsigned)microStalls);
   auto pcm=audio_tools::awc_pcm_snapshot();
   Serial.printf("[PCM] fill=%u/%u min=%d calls=%u underruns=%u missing_bytes=%u max_gap_ms=%u max_read_ms=%u short_writes=%u dropped_bytes=%u\n",(unsigned)a2dpPtr->buffer().available(),(unsigned)a2dpPtr->buffer().size(),pcm.calls?(int)pcm.min_fill:-1,(unsigned)pcm.calls,(unsigned)pcm.underruns,(unsigned)pcm.missing,(unsigned)pcm.max_gap,(unsigned)pcm.max_read,(unsigned)pcm.short_writes,(unsigned)pcm.dropped);
   maxCopyMs=0;lastLogMs=now;bytesCopied=0;mem("runtime");
 }
 delay(btConnected?1:100);
}
