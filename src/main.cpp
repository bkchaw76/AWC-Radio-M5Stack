#include <Arduino.h>
#include <WiFi.h>
#include <Wire.h>
#include <Preferences.h>
#include <esp_heap_caps.h>
#include "AudioTools.h"
#include "AudioTools/Communication/AudioHttp.h"
#include "AudioTools/AudioCodecs/CodecAACHelix.h"
#include "PcmOutput.h"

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

static URLStream* urlPtr=nullptr;

static AACDecoderHelix* aacPtr=nullptr;
static EncodedAudioStream* decoderPtr=nullptr;
static PcmOutput* a2dpPtr=nullptr;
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
// HTTP task exclusively owns URLStream and socket. Consumer owns decoder.
static constexpr uint32_t NET_CAP=262144;
static uint8_t* netData=nullptr;
static std::atomic<uint32_t> nh{0},nt{0},netBytes{0},netRecoveries{0};
static std::atomic<bool> netWanted{false},netOnline{false},netBoundary{false};
static uint32_t netFill(){return nh.load(std::memory_order_acquire)-nt.load(std::memory_order_relaxed);}
static void networkTask(void*){
 uint8_t chunk[1024];
 bool opened=false;
 uint32_t last=0,window=0,received=0,retry=0;
 for(;;){
   uint32_t now=millis();
   if(!netWanted.load()){
     if(opened){urlPtr->end();opened=false;netOnline=false;netBoundary=true;}
     delay(20);continue;
   }
   if(!opened){
     if(netBoundary.load() || now-retry<500){delay(10);continue;}
     if(WiFi.status()!=WL_CONNECTED){WiFi.reconnect();retry=now;delay(100);continue;}
     opened=urlPtr->begin(STREAM_URL,"*/*");
     netOnline=opened;last=window=millis();received=0;retry=last;
     Serial.printf("[NET] open=%d\n",opened);
     if(!opened){urlPtr->end();delay(500);}
     continue;
   }
   uint32_t h=nh.load(std::memory_order_relaxed),free=NET_CAP-(h-nt.load(std::memory_order_acquire));
   if(free<sizeof(chunk)){last=window=now;received=0;delay(5);continue;}
   int avail=urlPtr->available();
   size_t n=avail>0?urlPtr->readBytes(chunk,min((size_t)avail,sizeof(chunk))):0;
   now=millis();
   if(n){
     uint32_t pos=h&(NET_CAP-1),first=min((uint32_t)n,NET_CAP-pos);
     memcpy(netData+pos,chunk,first);memcpy(netData,chunk+first,n-first);
     nh.store(h+n,std::memory_order_release);netBytes.fetch_add(n);received+=n;last=now;
   }
   bool slow=now-window>=5000 && received<40000;
   bool dead=!n && !httpClientPtr->connected();
   if(dead || now-last>=2500 || slow || WiFi.status()!=WL_CONNECTED){
     Serial.printf("[NET RECOVERY] dead=%d slow=%d bytes=%u fill=%u\n",dead,slow,(unsigned)received,(unsigned)netFill());
     urlPtr->end();opened=false;netOnline=false;netRecoveries.fetch_add(1);netBoundary=true;retry=millis();
   }else if(now-window>=5000){window=now;received=0;}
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
 Serial.println("AudioTools AAC experiment 02.10 - AAC-LC 128kbps - independent HTTP reader");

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
 static PcmOutput a2dp;
 if(!a2dp.allocate()){Serial.println("[PCM] PSRAM allocation failed");return;}
 Serial.println("[PCM] PSRAM verified: 262144 bytes, prefill=65536");
 mem("after A2DP constructor");
 a2dp.source().set_auto_reconnect(true);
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
 Serial.println("[NET] PSRAM verified: 262144 bytes");
 url.setPowerSave(true);
 url.setConnectionClose(true);
 a2dp.source().set_on_audio_state_changed(onA2dpAudioState,nullptr);
 mem("before A2DP begin");
 a2dp.start(true);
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
 Serial.println("[VOLUME] 100% - hold A/C to adjust");
 if(!resetCodec()){Serial.println("[AAC] decoder init failed");return;}
 if(xTaskCreatePinnedToCore(networkTask,"awc-http",4096,nullptr,1,nullptr,0)!=pdPASS){Serial.println("[NET] task creation failed");return;}
 netWanted=true;
 lastLogMs=millis();
 mem("after network task");
}
void loop(){
 if(!a2dpPtr || !codecStarted){delay(100);return;}
 serviceVolume();
 sampleMedia();
 bool btConnected=a2dpPtr->isConnected();
 if(btConnected!=btWasConnected){
   btWasConnected=btConnected;
   Serial.printf("[A2DP] %s\n",btConnected?"Reconnected":"Disconnected");
   if(!btConnected){
     a2dpPtr->clear();
     ++btLosses;btDownSince=millis();btRestartAttempted=false;
     netWanted=false;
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
   a2dpPtr->start(false);
   Serial.println("[BT RECOVERY] start requested");
   mem("after BT restart");
 }
 // Drain old compressed bytes before acknowledging a connection boundary.
 if(!btConnected && netBoundary.load()){
   nt.store(nh.load(std::memory_order_acquire),std::memory_order_release);
   resetCodec();netBoundary=false;
 }
 if(btConnected){
   uint32_t available=netFill();
   if(available && a2dpPtr->fill()<=PcmOutput::capacity-65536){
     uint8_t chunk[512];
     uint32_t t=nt.load(std::memory_order_relaxed),n=min(available,(uint32_t)sizeof(chunk));
     uint32_t pos=t&(NET_CAP-1),first=min(n,NET_CAP-pos);
     memcpy(chunk,netData+pos,first);memcpy(chunk+first,netData,n-first);
     uint32_t start=millis();
     decoderPtr->write(chunk,n);
     nt.store(t+n,std::memory_order_release);bytesCopied+=n;
     uint32_t elapsed=millis()-start;
     if(elapsed>maxCopyMs)maxCopyMs=elapsed;
     if(elapsed>=80)++microStalls;
   }
   if(netBoundary.load() && netFill()==0){resetCodec();netBoundary=false;}
 }
 streamActive=netOnline.load();
 recoveries=netRecoveries.load();
 auto mediaState=sampleMedia();
 uint32_t now=millis();
 if(now-lastLogMs>=5000){
   Serial.printf("[STAT] %u B/s RSSI=%d active=%d bt=%d media=%s recoveries=%u uptime=%u\n",(unsigned)((uint64_t)bytesCopied*1000/(now-lastLogMs)),WiFi.RSSI(),streamActive,btConnected,mediaName(mediaState),(unsigned)recoveries,(unsigned)now);
   Serial.printf("[NET] rx=%u B/s fill=%u/%u boundary=%d\n",(unsigned)((uint64_t)netBytes.exchange(0)*1000/(now-lastLogMs)),(unsigned)netFill(),(unsigned)NET_CAP,(int)netBoundary.load());
   Serial.printf("[BT STAT] losses=%u restarts=%u max_copy_ms=%u slow_copies=%u\n",(unsigned)btLosses,(unsigned)btRestarts,(unsigned)maxCopyMs,(unsigned)microStalls);
   auto pcm=a2dpPtr->snapshot();
   Serial.printf("[PCM] fill=%u/%u min=%d calls=%u underruns=%u missing_bytes=%u max_gap_ms=%u max_read_ms=%u short_writes=%u dropped_bytes=%u prefill_calls=%u\n",(unsigned)a2dpPtr->fill(),(unsigned)PcmOutput::capacity,pcm.calls?(int)pcm.min_fill:-1,(unsigned)pcm.calls,(unsigned)pcm.underruns,(unsigned)pcm.missing,(unsigned)pcm.max_gap,(unsigned)pcm.max_read,(unsigned)pcm.short_writes,(unsigned)pcm.dropped,(unsigned)pcm.prefill_calls);
   maxCopyMs=0;lastLogMs=now;bytesCopied=0;mem("runtime");
 }
 delay(btConnected?1:100);
}
