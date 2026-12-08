#include <new>
#include <esp_heap_caps.h>
#include <esp_system.h>
#include <M5Unified.h>
#include <WiFi.h>

#include <Preferences.h>
#include <HTTPClient.h>
#include <ArduinoJson.h>
#include <AudioFileSourceHTTPStream.h>
#include <AudioGeneratorMP3.h>
#include <AudioOutput.h>
#include <vector>
#include "AudioOutputM5Speaker.h"
#include <AudioFileSourceBuffer.h>
#include <atomic>
#include <math.h>
#include <LittleFS.h>
#include <mbedtls/sha256.h>
static constexpr int networkSize=262144, codecSize=29192;
void* networkMemory=nullptr;
void* codecMemory=nullptr;
AudioFileSourceBuffer* buffered=nullptr;
const char* server="http://192.168.8.8:8088";
std::vector<String> stations;
AudioFileSourceHTTPStream* source=nullptr;
AudioGeneratorMP3* decoder=nullptr;
#include <BluetoothA2DPSource.h>
static constexpr uint32_t btRingSize=8192;
static Frame* btRing=nullptr;
static std::atomic<uint32_t> btWrite{0},btRead{0},btUnderruns{0};
static std::atomic<bool> radioBluetoothOnly{false},radioWorkerReady{false};
static std::atomic<bool> btReady{false},btPlaying{false},btPrefilled{false};
static std::atomic<int> btVolume{64};
static int32_t btFramesCallback(Frame* frames,int32_t count){
 uint32_t r=btRead.load(),w=btWrite.load(std::memory_order_acquire);
 if(!btPlaying.load()){r=w;btPrefilled=false;}
 else if(w-r>=4096)btPrefilled=true;
 for(int i=0;i<count;i++){
  if(btPlaying.load()&&btPrefilled.load()&&r!=w){frames[i]=btRing[r++&(btRingSize-1)];}
  else{frames[i].channel1=frames[i].channel2=0;btPrefilled=false;if(btPlaying.load())btUnderruns++;}
 }
 btRead.store(r,std::memory_order_release);return count;
}
class RoutedOutput:public AudioOutputM5Speaker{
 public:
 using AudioOutputM5Speaker::AudioOutputM5Speaker;
 int16_t btMonitor[1024];size_t btMonitorIndex=0;
 bool begin() override{if(radioBluetoothOnly.load())hertz=0;return AudioOutputM5Speaker::begin();}
 bool SetRate(int hz) override{if(radioBluetoothOnly.load())Serial.printf("BT MP3 sample rate=%d\n",hz);return AudioOutputM5Speaker::SetRate(hz); }
 bool ConsumeSample(int16_t sample[2]) override{
  // ESP8266Audio first submits a stored sample before decoding the first frame.
  if(radioBluetoothOnly.load()&&btReady.load()&&getRate()==0)return true;
  if(!btReady.load()||getRate()!=44100){btPlaying=false;if(radioBluetoothOnly.load())return false;return AudioOutputM5Speaker::ConsumeSample(sample);}
  uint32_t w=btWrite.load();if(w-btRead.load(std::memory_order_acquire)>=btRingSize)return false;
  btPlaying=true;int v=btVolume.load();
  btRing[w&(btRingSize-1)].channel1=(int32_t)sample[0]*v/255;
  btRing[w&(btRingSize-1)].channel2=(int32_t)sample[1]*v/255;
  btWrite.store(w+1,std::memory_order_release);
  _frames++;if(_monitor){btMonitor[btMonitorIndex++]=sample[0];btMonitor[btMonitorIndex++]=sample[1];if(btMonitorIndex>=1024){_monitor(_monitor_arg,btMonitor,512);btMonitorIndex=0;}}
  return true;
 }
 bool stop() override{if(btPlaying.exchange(false)){btMonitorIndex=0;btPrefilled=false;}return AudioOutputM5Speaker::stop();}
};
RoutedOutput output(&M5.Speaker,0);
std::atomic<unsigned> pcmPeak{0};
std::atomic<unsigned> pcmFrames{0};
std::atomic<unsigned> bands[8];
struct SpectrumFrame {unsigned rate,count;int16_t mono[1024];};
QueueHandle_t spectrumQueue=nullptr;
std::atomic<unsigned> audioBufferLevel{0};
void monitorPCM(void*,const int16_t* data,size_t frames){
 if(!data||!frames){pcmPeak=0;for(auto& b:bands)b=0;return;}
 unsigned peak=0;for(size_t i=0;i<frames*2;i++){unsigned v=abs((int)data[i]);if(v>peak)peak=v;}
 pcmPeak=peak;pcmFrames+=frames;
 static unsigned skip=0;if(++skip%4||!spectrumQueue)return;
 SpectrumFrame f;f.rate=output.getRate();f.count=min((size_t)1024,frames);
 for(unsigned i=0;i<f.count;i++)f.mono[i]=((int)data[2*i]+data[2*i+1])/2;
 xQueueOverwrite(spectrumQueue,&f);
}
void spectrumTask(void*){
 SpectrumFrame f;const float freq[8]={80,160,320,640,1250,2500,5000,10000};
 for(;;){if(xQueueReceive(spectrumQueue,&f,portMAX_DELAY)!=pdTRUE||f.rate<22000||!f.count)continue;
 for(int b=0;b<8;b++){float c=2*cosf(6.2831853f*freq[b]/f.rate),q1=0,q2=0;
 for(unsigned i=0;i<f.count;i++){float q=f.mono[i]+c*q1-q2;q2=q1;q1=q;}
 float p=sqrtf(fmaxf(0,q1*q1+q2*q2-c*q1*q2))/f.count;
 bands[b]=(unsigned)fminf(24,fmaxf(0,8*log10f(1+p/20)));
 }vTaskDelay(1);}
}
int selected=0, page=0, top=0, volume=64;
String radioStatus="Ready";
struct MetaRequest {char station[128];};
struct MetaResult {char station[128],title[128],artist[128],art[128];};
struct ArtRequest {char path[256];};
struct ArtResult {char path[256];uint8_t* data;size_t size;};
QueueHandle_t artRequests,artResults,logoRequests,logoResults;
String wantedArt,loadedArt;
uint8_t* artData=nullptr;size_t artSize=0;
void requestArt(const String& original){String path=original+(original.startsWith("/api/artwork/")?"?size=160":"?size=128");if(path==wantedArt)return;wantedArt=path;loadedArt="";free(artData);artData=nullptr;artSize=0;ArtRequest req={};path.toCharArray(req.path,sizeof(req.path));xQueueOverwrite(artRequests,&req);}
bool artCacheReady=false;
std::atomic<unsigned> cacheUsed{0},cacheTotal{0};
std::atomic<bool> clearCache{false};
void cacheStats(){if(!artCacheReady)return;cacheUsed=LittleFS.usedBytes();cacheTotal=LittleFS.totalBytes();Serial.printf("Artwork cache: %u / %u bytes\n",cacheUsed.load(),cacheTotal.load());}
void clearArtworkFiles(){if(!artCacheReady)return;for(;;){File dir=LittleFS.open("/art");if(!dir)break;File f=dir.openNextFile();String path=f?String(f.path()):String();f.close();dir.close();if(path.isEmpty()||!LittleFS.remove(path))break;vTaskDelay(1);}cacheStats();}
String cacheName(const char* path){unsigned char digest[32];mbedtls_sha256_ret((const unsigned char*)path,strlen(path),digest,0);char hex[65];for(int i=0;i<32;i++)snprintf(hex+i*2,3,"%02x",digest[i]);return String("/art/")+hex;}
void trimArtCache(size_t incoming){
 while(LittleFS.totalBytes()-LittleFS.usedBytes()<incoming+65536){
 File dir=LittleFS.open("/art");if(!dir)return;String victim;time_t oldest=0;File f=dir.openNextFile();
 while(f){if(!f.isDirectory()&&(victim.isEmpty()||f.getLastWrite()<oldest)){victim=f.path();oldest=f.getLastWrite();}f.close();f=dir.openNextFile();}
 dir.close();if(victim.isEmpty()||!LittleFS.remove(victim))break;
 }
}
std::atomic<bool> playing{false};
void saveArtCache(const String& key,const uint8_t* p,size_t n){trimArtCache(n);File f=LittleFS.open(key+".tmp","w");if(f){size_t written=f.write(p,n);f.close();if(written==n){if(LittleFS.exists(key))LittleFS.remove(key);if(!LittleFS.rename(key+".tmp",key))LittleFS.remove(key+".tmp");}else LittleFS.remove(key+".tmp");}}
void artTask(void*){ArtRequest req;struct Pending {String key;uint8_t* data;size_t size;};std::vector<Pending> pending;size_t pendingBytes=0;for(;;){
 if(!playing&&!pending.empty()){auto item=pending.front();pending.erase(pending.begin());pendingBytes-=item.size;if(artCacheReady&&!LittleFS.exists(item.key))saveArtCache(item.key,item.data,item.size);free(item.data);cacheStats();vTaskDelay(1);}

 if(clearCache.exchange(false)){for(auto &item:pending)free(item.data);pending.clear();pendingBytes=0;clearArtworkFiles();}
 bool listLogo=false;if(xQueueReceive(artRequests,&req,0)!=pdTRUE){if(xQueueReceive(logoRequests,&req,pdMS_TO_TICKS(50))!=pdTRUE)continue;listLogo=true;}if(!req.path[0])continue;
 String key=cacheName(req.path);uint8_t* p=nullptr;size_t n=0;
 if(artCacheReady&&LittleFS.exists(key)){File f=LittleFS.open(key,"r");if(f){n=f.size();if(n>0&&n<=524288){p=(uint8_t*)ps_malloc(n);if(p&&f.read(p,n)!=n){free(p);p=nullptr;}}f.close();if(p)Serial.println("Artwork: cache hit");}}
 if(!p&&playing&&audioBufferLevel.load()<16384){xQueueSend(listLogo?logoRequests:artRequests,&req,0);vTaskDelay(pdMS_TO_TICKS(250));continue;}
 if(!p){HTTPClient h;h.setTimeout(2500);h.setConnectTimeout(2000);h.useHTTP10(true);if(!h.begin(String(server)+req.path))continue;int code=h.GET(),len=h.getSize();
 if(code==200&&len>0&&len<=524288){n=len;p=(uint8_t*)ps_malloc(n);if(p&&h.getStream().readBytes(p,n)!=n){free(p);p=nullptr;}}h.end();
 if(p&&artCacheReady){if(!playing)saveArtCache(key,p,n);else if(pendingBytes+n<=512*1024){bool duplicate=false;for(auto &item:pending)if(item.key==key)duplicate=true;if(!duplicate){uint8_t* copy=(uint8_t*)ps_malloc(n);if(copy){memcpy(copy,p,n);pending.push_back({key,copy,n});pendingBytes+=n;}}}}
 }
 if(!playing)cacheStats();
 if(p){ArtResult res={};strlcpy(res.path,req.path,sizeof(res.path));res.data=p;res.size=n;if(xQueueSend(listLogo?logoResults:artResults,&res,0)!=pdTRUE)free(p);}
}}
QueueHandle_t metaRequests,metaResults;
String songTitle,songArtist;
String encoded(const String& name);
void metaTask(void*){
 MetaRequest req;
 for(;;){if(xQueueReceive(metaRequests,&req,portMAX_DELAY)!=pdTRUE)continue;
 if(radioBluetoothOnly.load()&&(!btReady.load()||audioBufferLevel.load()<32768))continue;
 MetaResult res={};strlcpy(res.station,req.station,sizeof(res.station));
 HTTPClient h;h.setTimeout(2500);h.setConnectTimeout(2000);
 if(h.begin(String(server)+"/api/stations/"+encoded(String(req.station))+"/now")){
 if(h.GET()==200){JsonDocument doc;if(!deserializeJson(doc,h.getString())){
 String kind=doc["kind"]|"song";kind.toLowerCase();
 if(kind=="song"||kind.isEmpty()){
  strlcpy(res.title,doc["title"]|"",sizeof(res.title));strlcpy(res.artist,doc["artist"]|"",sizeof(res.artist));strlcpy(res.art,doc["artwork"]|"",sizeof(res.art));
 }else{
  String category=kind=="jingles"||kind=="jingle"?"Jingles":kind=="ads"||kind=="ad"?"Advertisement":kind=="talk"?"Talk":kind=="news"?"News":kind=="dj"?"DJ":kind;
  if(category.length())category[0]=toupper((unsigned char)category[0]);
  strlcpy(res.title,category.c_str(),sizeof(res.title));
 }
 xQueueOverwrite(metaResults,&res);}}h.end();}
 }
}

String encoded(const String& name) {
  String out; const char* hex="0123456789ABCDEF";
  for(unsigned char c: name) { if(isalnum(c)&&c<128 || c=='-'||c=='_'||c=='.') out+=(char)c; else {out+='%';out+=hex[c>>4];out+=hex[c&15];} }
  return out;
}
void stopAudio(){Serial.println("Radio: closing previous stream");if(decoder){if(decoder->isRunning())decoder->stop();delete decoder;decoder=nullptr;} if(buffered){buffered->close();delete buffered;buffered=nullptr;} if(source){source->close();delete source;source=nullptr;} output.stop();pcmPeak=0;pcmFrames=0;Serial.println("Radio: stream closed");}
bool loadStations(){
  HTTPClient http; http.setTimeout(3500); http.begin(String(server)+"/api/stations");
  int code=http.GET(); stations.clear();
  if(code==200){JsonDocument doc; if(!deserializeJson(doc,http.getString())) for(JsonObject item:doc.as<JsonArray>()){const char* n=item["name"];if(n)stations.push_back(String(n));}}
  http.end(); selected=0;top=0;radioStatus=stations.empty()?"Server unavailable":"Ready";return !stations.empty();
}
QueueHandle_t audioCommands;

std::atomic<int> audioState{0};
struct AudioCommand { bool play; char url[512]; };
void stopRadio(){AudioCommand c={};xQueueOverwrite(audioCommands,&c);playing=false;}
int lastRadioStation=-1;
void startRadio(){
 if(radioBluetoothOnly.load()&&!btReady.load()){radioStatus="Waiting for BT audio";Serial.println("Radio: waiting for A2DP audio state");return;}
 if(!radioWorkerReady.load()){radioStatus="Radio worker unavailable";Serial.println("Radio: worker not started");return;}
 if(stations.empty())return;
 if(lastRadioStation!=selected){songTitle="";songArtist="";requestArt("/api/logo/"+encoded(stations[selected]));lastRadioStation=selected;}MetaRequest req={};stations[selected].toCharArray(req.station,sizeof(req.station));xQueueOverwrite(metaRequests,&req);
 AudioCommand c={};c.play=true;
 String url=String(server)+"/api/stations/"+encoded(stations[selected])+"/stream?codec=mp3&bitrate=128";
 url.toCharArray(c.url,sizeof(c.url));xQueueOverwrite(audioCommands,&c);playing=true;audioState=1;radioStatus="Connecting";
}
void audioStep(){
 AudioCommand c;
 static uint32_t frames=0, lastLog=0; static unsigned minFill=networkSize,lowSamples=0;
  if(xQueueReceive(audioCommands,&c,0)==pdTRUE){
   stopAudio();audioBufferLevel=0;minFill=networkSize;lowSamples=0;audioState=c.play?1:0;
   if(c.play){
    audioState=1;
    if(!networkMemory||!codecMemory){audioState=3;return;}
    Serial.println("Radio: opening HTTP stream");
    source=new(std::nothrow) AudioFileSourceHTTPStream();
    if(!source){audioState=3;return;}
    source->useHTTP10(); // Request close-delimited MP3, not HTTP/1.1 chunk framing.
    if(!source->open(c.url)){Serial.println("Radio: HTTP open failed");stopAudio();audioState=3;return;}
    buffered=new(std::nothrow) AudioFileSourceBuffer(source,networkMemory,networkSize);
    if(!buffered){stopAudio();audioState=3;return;}
    uint8_t dummy=0;buffered->read(&dummy,0);
    uint32_t start=millis();
    while(buffered->getFillLevel()<98304 && millis()-start<15000 && !uxQueueMessagesWaiting(audioCommands)){
      buffered->loop();vTaskDelay(1);
    }
    if(uxQueueMessagesWaiting(audioCommands))return;
    decoder=new(std::nothrow) AudioGeneratorMP3(codecMemory,codecSize);
    if(!decoder){stopAudio();audioState=3;return;}
    frames=output.getFrames();
    if(!decoder->begin(buffered,&output)){Serial.println("Radio: MP3 begin failed");stopAudio();audioState=3;}
   }
  }
  if(decoder){
   unsigned fill=buffered->getFillLevel();audioBufferLevel=fill;minFill=min(minFill,fill);if(fill<4096)lowSamples++;
   if(millis()-lastLog>=2000){lastLog=millis();Serial.printf("Audio buffer: min=%u lowSamples=%u\n",minFill,lowSamples);minFill=networkSize;lowSamples=0;Serial.printf("Audio: bytes=%lu buffer=%lu frames=%u rate=%lu peak=%u volume=%d\n",(unsigned long)source->getPos(),(unsigned long)buffered->getFillLevel(),pcmFrames.load(),(unsigned long)output.getRate(),pcmPeak.load(),M5.Speaker.getVolume());}
   if(!decoder->loop()){stopAudio();if(!uxQueueMessagesWaiting(audioCommands))audioState=3;}
   else if(output.getFrames()!=frames)audioState=2;
  }
}
void audioTask(void*){for(;;){audioStep();vTaskDelay(1);}}
Preferences prefs;

String ssid, password;

bool darkTheme = true;
String currentStatus;
unsigned long started = 0;


uint16_t fg(){return darkTheme?TFT_WHITE:0x1083;}
uint16_t panel(){return darkTheme?0x2128:0xE71C;}
#include "InterFonts.generated.h"
static M5Canvas fontSmall(&M5.Display),fontMedium(&M5.Display),fontLarge(&M5.Display);
static bool fontSmallReady=false,fontMediumReady=false,fontLargeReady=false;
template<class Display> void uiFont(Display& d,float size){
 auto& small=fontSmall;auto& medium=fontMedium;auto& large=fontLarge;
 bool readySmall=fontSmallReady,readyMedium=fontMediumReady,readyLarge=fontLargeReady;

 d.setTextSize(1);
 if(size>=2)d.setFont(readyLarge?large.getFont():&fonts::DejaVu18);
 else if(size>=1.5f)d.setFont(readyMedium?medium.getFont():&fonts::DejaVu12);
 else d.setFont(readySmall?small.getFont():&fonts::DejaVu9);
}
void label(int x,int y,const String& text,int size=2,uint16_t color=0xffff){
  uiFont(M5.Display,size);M5.Display.setTextColor(color);M5.Display.setCursor(x,y);M5.Display.print(text);
}
void tile(int x,int y,int w,int h,const String& title,const String& sub){
  M5.Display.fillRoundRect(x,y,w,h,10,panel());label(x+10,y+12,title,2,fg());label(x+10,y+h-19,sub,1,fg());
}
// Bluetooth state is published by the future A2DP connection controller.
// 0 = disconnected, 1 = connecting, 2 = connected.
std::atomic<uint8_t> bluetoothStatus{0};
// Experimental A2DP connection test, explicitly enabled over serial.
#include <BluetoothA2DPSource.h>
BluetoothA2DPSource* btSource=nullptr;
void btAudioChanged(esp_a2d_audio_state_t state,void*){Serial.printf("BT audio state=%d\n",(int)state);btReady=(state==ESP_A2D_AUDIO_STATE_STARTED);if(!btReady)btPlaying=false;}
char btTarget[128]={};
int32_t btSilence(uint8_t* data,int32_t len){memset(data,0,len);return len;}
void btConnection(esp_a2d_connection_state_t state,void*){
 if(state!=ESP_A2D_CONNECTION_STATE_CONNECTED){btReady=false;btPlaying=false;}
 bluetoothStatus.store(state==ESP_A2D_CONNECTION_STATE_CONNECTED?2:state==ESP_A2D_CONNECTION_STATE_CONNECTING?1:0);
}
struct BtDevice {char name[64];uint8_t mac[6];};
BtDevice btDevices[12]={};
int btCount=0,btTop=0;
portMUX_TYPE btLock=portMUX_INITIALIZER_UNLOCKED;
std::atomic<bool> radioBtStarted{false},btSelect{false};
uint8_t btChosen[6]={};
uint8_t btSaved[6]={};
bool btHasSaved=false;
bool btDiscover(const char* name,esp_bd_addr_t mac,int){
 bool match=false;
 portENTER_CRITICAL(&btLock);
 int i=0;for(;i<btCount;i++)if(!memcmp(btDevices[i].mac,mac,6))break;
 if(i<12){if(i==btCount)btCount++;memcpy(btDevices[i].mac,mac,6);strlcpy(btDevices[i].name,name?name:"Unknown",64);}
 match=btSelect.load()&&!memcmp(btChosen,mac,6);
 portEXIT_CRITICAL(&btLock);
 return match;
}
void btDiag(const char* stage){
 Serial.printf("BT %s: internal free=%u largest=%u stack=%u\n",stage,(unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT),(unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT),(unsigned)uxTaskGetStackHighWaterMark(nullptr));Serial.flush();
}
void btInit(){
 btDiag("before allocation");
 btSource=new(std::nothrow) BluetoothA2DPSource();
 if(!btSource){Serial.println("BT allocation failed");radioBtStarted=false;bluetoothStatus=0;return;}
 btDiag("allocated");
 btSource->set_local_name("GTA VI Radio");
 Preferences saved;saved.begin("bt-device",true);
 btHasSaved=saved.getBytesLength("mac")==6;
 if(btHasSaved){saved.getBytes("mac",btSaved,6);memcpy(btChosen,btSaved,6);btSelect=true;String name=saved.getString("name","Saved device");memcpy(btDevices[0].mac,btSaved,6);strlcpy(btDevices[0].name,name.c_str(),64);btCount=1;}
 saved.end();
 if(btHasSaved)btSource->set_auto_reconnect(btSaved);else btSource->set_auto_reconnect(false);
 btSource->set_data_callback_in_frames(btFramesCallback);
 btSource->set_on_audio_state_changed(btAudioChanged,nullptr);
 btSource->set_on_connection_state_changed(btConnection,nullptr);
 btSource->set_ssid_callback(btDiscover);
 btDiag("before start");
 btSource->start();
 btDiag("after start");
}
void startBtScan(){
 if(playing||radioBtStarted.load())return;
 Preferences boot;boot.begin("bt-boot",false);boot.putBool("once",true);boot.end();ESP.restart();
}
void serviceBluetoothTest(){
 static TaskHandle_t btMetaTask=nullptr;
 static uint32_t lastMetaAttempt=0;
 if(radioBluetoothOnly.load()&&btReady.load()&&!btMetaTask&&millis()-lastMetaAttempt>=5000){
  lastMetaAttempt=millis();
  if(heap_caps_get_free_size(MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT)>=16000&&heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT)>=8000){
   if(xTaskCreatePinnedToCore(metaTask,"btmetadata",6144,nullptr,1,&btMetaTask,0)==pdPASS)btDiag("metadata worker started");
   else btMetaTask=nullptr;
  }
 }
 if(!radioBluetoothOnly.load())return;
 if(btReady.load()&&btSelect.load()){
  BtDevice device={};bool found=false;
  portENTER_CRITICAL(&btLock);
  for(int i=0;i<btCount;i++)if(!memcmp(btChosen,btDevices[i].mac,6)){device=btDevices[i];found=true;break;}
  portEXIT_CRITICAL(&btLock);
  if(found&&(!btHasSaved||memcmp(btSaved,device.mac,6))){
   Preferences saved;if(saved.begin("bt-device",false)){if(saved.putBytes("mac",device.mac,6)==6){saved.putString("name",device.name);memcpy(btSaved,device.mac,6);btHasSaved=true;Serial.printf("BT saved device: %s\n",device.name);}saved.end();}
  }
 }
 if(btReady.load()&&!radioWorkerReady.exchange(true))btDiag("BT audio using application loop");
 static uint32_t lastResume=0;
 if(bluetoothStatus.load()==2&&!btReady.load()&&radioWorkerReady.load()&&playing&&millis()-lastResume>=3000){
  lastResume=millis();
  esp_err_t result=esp_a2d_media_ctrl(ESP_A2D_MEDIA_CTRL_START);
  Serial.printf("BT resume request: %s\n",esp_err_to_name(result));
 }
 audioStep();
}
void statusIcons(bool force=false){
 static M5Canvas wifi(&M5.Display),battery(&M5.Display),percent(&M5.Display),bt(&M5.Display);
 static int oldBt=0;
 static int oldBars=-1,oldLevel=-999;
 static bool oldCharging=false,oldTheme=false;
 force=force||oldTheme!=darkTheme;
 uint16_t bg=darkTheme?0x1083:0xF79E;
 uint16_t muted=darkTheme?0x52AA:0xBDF7;
 int btState=bluetoothStatus.load();
 if(btState!=oldBt||(force&&btState)){
  if(!bt.getBuffer()){bt.setPsram(true);bt.setColorDepth(16);if(!bt.createSprite(20,29))return;}
  if(bt.getBuffer()){
   bt.fillSprite(bg);
   if(btState){uint16_t c=btState==2?0x045F:muted;
    bt.drawLine(10,4,10,23,c);bt.drawLine(10,4,16,10,c);bt.drawLine(16,10,4,20,c);
    bt.drawLine(10,23,16,17,c);bt.drawLine(16,17,4,7,c);}
   bt.pushSprite(210,5);oldBt=btState;
  }
 }
 bool connected=WiFi.status()==WL_CONNECTED;
 int rssi=connected?WiFi.RSSI():-100;
 int bars=!connected?0:rssi>=-55?4:rssi>=-67?3:rssi>=-78?2:1;
 int raw=M5.Power.getBatteryLevel(),level=raw<0?-1:constrain(raw,0,100);
 bool charging=M5.Power.isCharging();
 if(force||bars!=oldBars){
  if(!wifi.getBuffer()){wifi.setPsram(true);wifi.setColorDepth(16);if(!wifi.createSprite(26,29))return;}
  if(wifi.getBuffer()){wifi.fillSprite(bg);for(int i=0;i<4;i++){int h=4+i*4;wifi.fillRoundRect(3+i*5,20-h,4,h,1,i<bars?0x045F:muted);}
   if(!connected)wifi.drawLine(2,3,23,22,0xF800);
   wifi.pushSprite(230,5);oldBars=bars;}
 }
 if(force||level!=oldLevel||charging!=oldCharging){
  if(!battery.getBuffer()){battery.setPsram(true);battery.setColorDepth(16);if(!battery.createSprite(33,29))return;}
  if(battery.getBuffer()){battery.fillSprite(bg);
   uint16_t color=charging?0x05E0:level>=0&&level<=20?0xF800:fg();
   battery.drawRoundRect(2,5,27,14,3,fg());battery.fillRect(29,9,2,6,fg());
   if(level>=0){int w=level*21/100;if(w)battery.fillRect(5,8,w,8,color);}
   if(charging){battery.fillTriangle(17,3,9,13,17,13,0x0000);battery.fillTriangle(13,21,22,10,13,10,0x0000);battery.fillTriangle(16,5,11,12,16,12,0xFFE0);battery.fillTriangle(14,19,20,11,14,11,0xFFE0);}
   battery.pushSprite(256,5);oldCharging=charging;}
 }
 if(force||level!=oldLevel){
  if(!percent.getBuffer()){percent.setPsram(true);percent.setColorDepth(16);if(!percent.createSprite(31,29))return;}
  if(percent.getBuffer()){percent.fillSprite(bg);uiFont(percent,1);percent.setTextColor(fg());String t=level<0?"--%":String(level)+"%";percent.setCursor(max(0,31-percent.textWidth(t)),7);percent.print(t);percent.pushSprite(289,5);oldLevel=level;}
 }
 oldTheme=darkTheme;
}
void drawRadioArt(){
    M5.Display.fillRoundRect(12,48,116,116,8,panel());
    M5.Display.drawCircle(70,101,34,0x6473);
    M5.Display.drawCircle(70,101,13,0x045F);
    M5.Display.fillCircle(70,101,3,fg());
    label(28,149,"GTA VI RADIO",1,fg());
    if(artData&&artSize){if(loadedArt.startsWith("/api/artwork/"))M5.Display.drawJpg(artData,artSize,12,48,116,116,0,0,0.0f,0.0f);else M5.Display.drawPng(artData,artSize,12,48,116,116,0,0,0.0f,0.0f);}
}
M5Canvas titleCanvas(&M5.Display);
String marqueeTitle;
uint32_t marqueeStart=0;
int marqueeLast=-1;
bool marqueeDone=false;
void drawSongTitle(bool force=true){
 if(!titleCanvas.getBuffer()){titleCanvas.setPsram(true);titleCanvas.setColorDepth(16);if(!titleCanvas.createSprite(180,20))return;}
 uiFont(titleCanvas,1.5f);titleCanvas.setTextColor(fg());titleCanvas.setTextWrap(false,false);
 if(marqueeTitle!=songTitle){marqueeTitle=songTitle;marqueeStart=millis();marqueeLast=-1;marqueeDone=false;}
 int travel=max(0,(int)titleCanvas.textWidth(songTitle)-176);
 uint32_t elapsed=millis()-marqueeStart;
 int offset=0;
 if(travel&&!marqueeDone&&elapsed>=1200){
  offset=min(travel,(int)((elapsed-1200)/45));
  if(elapsed>=1200+(uint32_t)travel*45+1000){marqueeDone=true;offset=0;}
 }
 if(!force&&offset==marqueeLast)return;
 marqueeLast=offset;
 titleCanvas.fillSprite(darkTheme?0x1083:0xF79E);
 titleCanvas.setCursor(-offset,2);titleCanvas.print(songTitle);titleCanvas.pushSprite(140,102);
}
void drawRadioMeta(){
    M5.Display.fillRect(138,46,182,96,darkTheme?0x1083:0xF79E);
    label(140,48,"LIVE RADIO",1,0x045F);
    String name=stations.empty()?"No stations":stations[selected];
    uiFont(M5.Display,2);
    int cut=name.length();while(cut>0&&M5.Display.textWidth(name.substring(0,cut))>176)cut--;
    if(cut<(int)name.length()){int space=name.substring(0,cut+1).lastIndexOf(' ');if(space>0)cut=space;}
    label(140,65,name.substring(0,cut),2,fg());
    String rest=name.substring(cut);rest.trim();
    if(M5.Display.textWidth(rest)>176){while(rest.length()&&M5.Display.textWidth(rest+"...")>176)rest.remove(rest.length()-1);rest+="...";}
    label(140,83,rest,2,fg());
    drawSongTitle();
    label(140,126,songArtist.substring(0,27),1,fg());
}
void drawRadioControls(){
    M5.Display.fillRect(138,143,182,18,darkTheme?0x1083:0xF79E);
    M5.Display.fillRect(0,218,320,22,darkTheme?0x1083:0xF79E);
    label(140,145,radioStatus,1,fg());
    uiFont(M5.Display,1);
    auto centered=[](int cx,const String& text){label(cx-M5.Display.textWidth(text)/2,222,text,1,fg());};
    centered(55,"Previous");centered(160,playing?"Stop":"Play");centered(265,"Next");
}
int wifiReturnPage=3;
struct Net {String name; int rssi; bool open;};
std::vector<Net> nets;
String newSSID,newPass,netMessage;
int netTop=0,keyMode=0;
bool scanning=false,testing=false,hidden=false,reveal=false;
uint32_t testStart=0;
void draw();
String keys(int row){
 const char* lower[]={"1234567890","qwertyuiop","asdfghjkl","zxcvbnm"};
 const char* symbols[]={"1234567890","!@#$%^&*()","-_=+[]{}",";:'\"<>?,./"};
 String k=keyMode==2?symbols[row]:lower[row];if(keyMode==1)k.toUpperCase();return k;
}
void scanWifi(){if(scanning)return;nets.clear();netTop=0;WiFi.scanDelete();WiFi.scanNetworks(true,true);scanning=true;page=7;draw();}
void testWifi(){if(!newSSID.length())return;stopRadio();radioStatus="Stopped";WiFi.disconnect(false,false);WiFi.begin(newSSID.c_str(),newPass.c_str());testing=true;testStart=millis();page=9;draw();}
void cancelTest(){testing=false;WiFi.disconnect(false,false);if(ssid.length())WiFi.begin(ssid.c_str(),password.c_str());page=6;draw();}

struct ListLogo {String path;uint16_t* pixels=nullptr;uint32_t requested=0;};
std::vector<ListLogo> listLogos;
M5Canvas logoDecode(&M5.Display);
M5Canvas stationCanvas(&M5.Display);
bool stationCanvasReady=false;
void drawStationRow(int i){
 int k=top+i;if(k>=(int)stations.size())return;
 int y=42+i*86;bool active=playing&&k==selected;uint16_t bg=active?0x1AAB:panel(),ink=active?0xffff:fg();
 if(!stationCanvasReady){stationCanvas.setPsram(true);stationCanvas.setColorDepth(16);stationCanvasReady=stationCanvas.createSprite(300,80)!=nullptr;}
 if(!stationCanvasReady){M5.Display.fillRoundRect(10,y,300,80,5,bg);label(94,y+30,stations[k].substring(0,20),2,ink);return;}
 stationCanvas.fillSprite(darkTheme?0x1083:0xF79E);stationCanvas.fillRoundRect(0,0,300,80,5,bg);
 if(active)stationCanvas.drawRoundRect(0,0,300,80,5,0x045F);
 if(k<(int)listLogos.size()&&listLogos[k].pixels)stationCanvas.pushImage(6,6,68,68,listLogos[k].pixels);else{stationCanvas.drawCircle(40,40,24,ink);stationCanvas.drawCircle(40,40,8,ink);}
 uiFont(stationCanvas,2);stationCanvas.setTextColor(ink);stationCanvas.setCursor(84,22);String name=stations[k];String line;while(name.length()){int cut=name.length();while(cut>0&&stationCanvas.textWidth(name.substring(0,cut))>190)cut--;if(!cut)break;if(cut<(int)name.length()){int space=name.substring(0,cut+1).lastIndexOf(' ');if(space>0)cut=space;}stationCanvas.print(name.substring(0,cut));name.remove(0,cut);name.trim();if(line.length())break;line="second";stationCanvas.setCursor(84,43);}
 if(active)stationCanvas.fillTriangle(278,33,278,47,289,40,ink);else{stationCanvas.drawLine(280,35,285,40,ink);stationCanvas.drawLine(285,40,280,45,ink);}
 stationCanvas.pushSprite(10,y);
}
void syncListLogos(){
 bool same=listLogos.size()==stations.size();
 if(same)for(size_t i=0;i<stations.size();i++)if(listLogos[i].path!="/api/logo/"+encoded(stations[i])+"?size=128"){same=false;break;}
 if(same)return;
 for(auto &l:listLogos)free(l.pixels);listLogos.clear();listLogos.resize(stations.size());
 for(size_t i=0;i<stations.size();i++)listLogos[i].path="/api/logo/"+encoded(stations[i])+"?size=128";
}
void drawStationList(){
 syncListLogos();M5.Display.fillRect(0,40,320,200,darkTheme?0x1083:0xF79E);
 for(int i=0;i<2;i++)drawStationRow(i);
 uiFont(M5.Display,1);auto center=[](int x,const String& t){label(x-M5.Display.textWidth(t)/2,222,t,1,fg());};
 center(55,"Up");center(160,stations.empty()?"0 / 0":String(top+1)+"-"+String(min(top+2,(int)stations.size()))+" / "+String(stations.size()));center(265,"Down");
}
void serviceListLogos(){
 if(WiFi.status()!=WL_CONNECTED)return;
 syncListLogos();
 ArtResult ar;
 if(xQueueReceive(logoResults,&ar,0)==pdTRUE){
  for(size_t i=0;i<listLogos.size();i++){auto &l=listLogos[i];if(l.path!=ar.path||l.pixels)continue;
   logoDecode.setColorDepth(16);
   logoDecode.setPsram(true);
   if(logoDecode.createSprite(68,68)){
    logoDecode.fillSprite(0x0000);
    if(logoDecode.drawPng(ar.data,ar.size,0,0,68,68,0,0,0.0f,0.0f)){
     l.pixels=(uint16_t*)ps_malloc(68*68*2);
     if(l.pixels)memcpy(l.pixels,logoDecode.getBuffer(),68*68*2);
    }
    logoDecode.deleteSprite();
   }
   if(page==1&&i>=(size_t)top&&i<(size_t)(top+2))drawStationRow(i-top);
   break;
  }
  free(ar.data);
 }
 // Preload one request at a time; visible rows first, then the remaining catalog.
 static uint32_t last=0;if(millis()-last< (playing?1500:150))return;
 for(int pass=0;pass<2;pass++){for(size_t i=0;i<listLogos.size();i++){
  bool visible=page==1&&i>=(size_t)top&&i<(size_t)(top+2);
  if((pass==0)!=visible)continue;
  auto &l=listLogos[i];if(l.pixels||(l.requested&&millis()-l.requested<30000))continue;
  if(playing&&!visible)continue;
  ArtRequest req={};l.path.toCharArray(req.path,sizeof(req.path));
  if(xQueueSend(logoRequests,&req,0)==pdTRUE){l.requested=millis();last=millis();}return;
 }}
}
M5Canvas homeNowCanvas(&M5.Display);
void drawHomeNow(){
 if(!homeNowCanvas.getBuffer()){homeNowCanvas.setPsram(true);homeNowCanvas.setColorDepth(16);if(!homeNowCanvas.createSprite(144,80))return;}
 homeNowCanvas.fillSprite(darkTheme?0x1083:0xF79E);
 homeNowCanvas.fillRoundRect(0,0,144,80,10,panel());
 auto line=[](int y,String v,float size,uint16_t color){
  uiFont(homeNowCanvas,size);homeNowCanvas.setTextColor(color);
  if(homeNowCanvas.textWidth(v)>124){while(v.length()&&homeNowCanvas.textWidth(v+"...")>124)v.remove(v.length()-1);v+="...";}
  homeNowCanvas.setCursor(10,y);homeNowCanvas.print(v);
 };
 line(8,"Now Playing",1.5f,fg());
 line(27,stations.empty()?"No station":stations[constrain(selected,0,(int)stations.size()-1)],1,0x045F);
 line(43,songTitle.length()?songTitle:radioStatus,1,fg());
 line(59,songArtist,1,fg());
 homeNowCanvas.pushSprite(164,48);
}
static const char* firmwareVersion="v1.0.0-beta.26";
void settingsIcon(int i,int x,int y){
 auto &d=M5.Display;uint16_t c=0x045F;
 switch(i){
 case 0:d.drawLine(x-9,y-5,x,y-8,c);d.drawLine(x,y-8,x+9,y-5,c);d.drawLine(x-5,y,x,y-2,c);d.drawLine(x,y-2,x+5,y,c);d.fillCircle(x,y+8,2,c);break;
 case 1:d.drawLine(x,y-9,x,y+9,c);d.drawLine(x,y-9,x+5,y-4,c);d.drawLine(x+5,y-4,x-5,y+5,c);d.drawLine(x,y+9,x+5,y+4,c);d.drawLine(x+5,y+4,x-5,y-5,c);break;
 case 2:d.drawRect(x-9,y-3,5,7,c);d.drawTriangle(x-4,y-3,x+2,y-8,x+2,y+8,c);d.drawLine(x+5,y-4,x+8,y,c);d.drawLine(x+8,y,x+5,y+4,c);break;
 case 3:d.drawCircle(x,y,4,c);for(int k=0;k<8;k++){float a=k*0.785398f;d.drawLine(x+6*cosf(a),y+6*sinf(a),x+9*cosf(a),y+9*sinf(a),c);}break;
 case 4:d.drawCircle(x,y,8,c);d.drawFastVLine(x,y-10,10,c);break;
 case 5:d.drawEllipse(x,y-6,8,3,c);d.drawFastVLine(x-8,y-6,12,c);d.drawFastVLine(x+8,y-6,12,c);d.drawEllipse(x,y+6,8,3,c);break;
 case 6:d.drawCircle(x,y,8,c);d.fillCircle(x,y-4,1,c);d.drawFastVLine(x,y-1,6,c);break;
 }
}
void settingsRow(int i,const String& name,const String& value){
 int y=42+(i<4?i:i-4)*43;
 M5.Display.fillRoundRect(10,y,300,39,6,panel());
 settingsIcon(i,25,y+19);
 uiFont(M5.Display,1.5);label(42,y+11,name,2,fg());
 uiFont(M5.Display,1);label(282-M5.Display.textWidth(value),y+14,value,1,fg());
 M5.Display.drawLine(293,y+15,297,y+19,fg());M5.Display.drawLine(297,y+19,293,y+23,fg());
}
void draw(){
  M5.Display.fillScreen(darkTheme?0x1083:0xF79E);
  if(page==3||page==15){label(12,10,"Settings",2,fg());label(145,13,page==3?"1/2":"2/2",1,fg());}else label(12,10,"GTA VI Radio",2,fg());statusIcons(true);
  M5.Display.drawFastHLine(12,35,296,0x045F);
  if(page==0){
    tile(12,48,144,80,"Radio",String(stations.size())+" stations");
    drawHomeNow();
    tile(12,136,144,80,"Settings","Appearance / audio");
    
  }else if(page==1){
    drawStationList();
  }else if(page==2){
    drawRadioArt();drawRadioMeta();drawRadioControls();
  }else if(page==3){
    settingsRow(0,"Wi-Fi",WiFi.status()==WL_CONNECTED?"Connected":"Offline");
    String btValue=radioBtStarted?"Scanning":"Off";
    if(bluetoothStatus==2){btValue="Connected";portENTER_CRITICAL(&btLock);for(int k=0;k<btCount;k++)if(!memcmp(btChosen,btDevices[k].mac,6)){char name[64];memcpy(name,btDevices[k].name,64);portEXIT_CRITICAL(&btLock);btValue=String(name).substring(0,18);goto btValueReady;}portEXIT_CRITICAL(&btLock);}
    btValueReady:
    settingsRow(1,"Bluetooth",btValue);
    settingsRow(2,"Audio output",radioBluetoothOnly.load()?"Bluetooth":"Speaker");
    settingsRow(3,"Display",darkTheme?"Dark":"Light");
    label(12,222,"Back",1,fg());label(145,222,"Home",1,fg());label(278,222,"Next",1,fg());
  }else if(page==15){
    settingsRow(4,"Startup","Home");
    settingsRow(5,"Storage","Artwork cache");
    settingsRow(6,"System",firmwareVersion);
    label(12,222,"Back",1,fg());label(145,222,"Home",1,fg());
  }else if(page==12){
    label(12,48,"System",2,fg());label(12,80,"GTA VI Radio",2,fg());label(12,108,firmwareVersion,2,fg());label(12,140,"M5Stack Core2",1,fg());label(12,218,"Back",2,fg());
  }else if(page==13){
    label(12,48,"Startup",2,fg());label(12,80,"Home screen",2,fg());label(12,108,"Resume playback not implemented",1,fg());label(12,218,"Back",2,fg());
  }else if(page==14){
    tile(12,48,296,64,darkTheme?"Dark theme":"Light theme","Tap to change");label(12,218,"Back",2,fg());
  }else if(page==10){
    label(12,44,"Bluetooth (test)",2,fg());
    label(12,65,playing?"Stop radio before scanning":bluetoothStatus==2?"Connected - Auto audio":radioBtStarted?"Discovering devices":"Scan restarts with Bluetooth",1,fg());
    BtDevice snapshot[12];int n;
    portENTER_CRITICAL(&btLock);n=btCount;memcpy(snapshot,btDevices,sizeof(snapshot));portEXIT_CRITICAL(&btLock);
    for(int j=0;j<3&&btTop+j<n;j++){int y=83+j*34;M5.Display.fillRoundRect(12,y,296,30,5,panel());label(20,y+7,String(snapshot[btTop+j].name).substring(0,26),2,fg());}
    label(12,190,"Up",1,fg());label(85,190,"Down",1,fg());label(220,190,"Scan",2,fg());label(12,218,"Back",2,fg());
    label(100,222,"Restart to turn off",1,fg());
  }else if(page==11){
    tile(12,48,296,64,"Built-in speaker",radioBluetoothOnly.load()?"Tap to switch (restart)":"Selected");
    tile(12,128,296,64,"Bluetooth",radioBluetoothOnly.load()?(btReady.load()?"Connected":"Pair in Bluetooth settings"):"Tap to switch (restart)");label(12,218,"Back",2,fg());
  }else if(page==4){
    tile(12,48,296,64,"Artwork cache",String(cacheUsed.load()/1024)+" / "+String(cacheTotal.load()/1024)+" KB");
    tile(12,128,296,64,"Clear artwork cache","Tap to confirm");label(12,216,"Back",2,fg());
  }else if(page==5){
    tile(12,48,296,64,"Delete cached images?","Wi-Fi settings are retained");tile(12,128,144,64,"Cancel","");tile(164,128,144,64,"Clear","");
  }else if(page==6){
    bool online=WiFi.status()==WL_CONNECTED;
    label(12,46,online?"Connected":"Disconnected",2,online?0x05E0:fg());
    label(12,72,(online?WiFi.SSID():ssid).substring(0,25),2,fg());
    label(12,99,"IP: "+WiFi.localIP().toString(),1,fg());
    label(12,116,online?"Signal: "+String(WiFi.RSSI())+" dBm":"No connection",1,fg());
    tile(12,140,296,58,"Change Wi-Fi network","Configure another access point");label(12,216,"Back",2,fg());label(12,202,netMessage,1,fg());
  }else if(page==7){
    if(scanning)label(12,60,"Scanning...",2,fg());
    else for(int i=0;i<4&&netTop+i<(int)nets.size();i++){auto &n=nets[netTop+i];int y=43+i*38;M5.Display.fillRoundRect(12,y,296,34,5,panel());label(20,y+3,n.name.substring(0,23),2,fg());label(20,y+21,String(n.rssi)+" dBm"+(n.open?"  Open":"  Secured"),1,fg());}
    label(12,198,"Back",1,fg());label(80,198,"Up",1,fg());label(132,198,"Down",1,fg());label(202,198,"Rescan",1,fg());label(12,222,"Hidden network",1,fg());
  }else if(page==8){
    String v=hidden?newSSID:newPass;if(!hidden&&!reveal){v="";for(unsigned i=0;i<newPass.length();i++)v+="*";}
    label(12,40,hidden?"Enter SSID":newSSID.substring(0,30),1,fg());M5.Display.fillRoundRect(10,53,300,25,4,panel());label(15,60,v.substring(v.length()>36?v.length()-36:0),1,fg());
    for(int row=0;row<4;row++){String k=keys(row);int left=(320-30*(int)k.length())/2;for(unsigned i=0;i<k.length();i++){int x=left+i*30;M5.Display.fillRoundRect(x,82+row*27,28,25,3,panel());label(x+8,89+row*27,k.substring(i,i+1),1,fg());}}
    label(10,194,"Shift",1,fg());label(65,194,"Symbols",1,fg());label(145,194,"Space",1,fg());label(210,194,"Del",1,fg());label(260,194,"Show",1,fg());label(12,222,"Back",1,fg());label(230,222,hidden?"Next":"Connect",1,fg());
  }else if(page==9){label(12,60,"Connecting...",2,fg());label(12,90,newSSID.substring(0,25),2,fg());label(12,216,"Cancel",2,fg());
  }
}
void changeStation(int delta){if(stations.empty()||WiFi.status()!=WL_CONNECTED)return;bool alreadyRadio=page==2;selected=(selected+delta+(int)stations.size())%(int)stations.size();startRadio();page=2;if(alreadyRadio){drawRadioMeta();drawRadioControls();}else draw();}
void touch(int x,int y){
  if(page==0){if(y>=48&&y<128){page=x<160?1:2;}else if(y>=136&&y<216){if(x<160)page=3;}}
  else if(page==1){if(y>=42&&y<214){int k=top+(y-42)/86;if(k<(int)stations.size()){selected=k;startRadio();page=2;}}else if(y>=218){if(x<110)top=max(0,top-2);else if(x>=210&&top+2<(int)stations.size())top+=2;drawStationList();return;}}
  else if(page==2){return;}
  else if(page==3||page==15){
    if(y>=42&&y<214){int row=(y-42)/43;if(page==3){switch(row){case 0:wifiReturnPage=3;page=6;break;case 1:page=10;break;case 2:page=11;break;case 3:page=14;break;}}else{switch(row){case 0:page=13;break;case 1:page=4;break;case 2:page=12;break;}}}
  }
  else if(page==12||page==13){if(y>=215)page=15;}
  else if(page==14){if(y>=48&&y<112){darkTheme=!darkTheme;prefs.putBool("darkTheme",darkTheme);}else if(y>=215)page=3;}
  else if(page==10){
   if(y>=83&&y<185){int k=btTop+(y-83)/34;portENTER_CRITICAL(&btLock);if(k<btCount){memcpy(btChosen,btDevices[k].mac,6);btSelect=true;}portEXIT_CRITICAL(&btLock);}
   else if(y>=185&&y<215){if(x>=200)startBtScan();else if(x<70)btTop=max(0,btTop-3);else {portENTER_CRITICAL(&btLock);if(btTop+3<btCount)btTop+=3;portEXIT_CRITICAL(&btLock);}}
   else if(y>=215)page=3;
  }
  else if(page==11){if(y>=48&&y<112&&radioBluetoothOnly.load()){Preferences boot;boot.begin("bt-boot",false);boot.remove("once");boot.end();ESP.restart();}else if(y>=128&&y<192){if(!radioBluetoothOnly.load()){Preferences boot;boot.begin("bt-boot",false);boot.putBool("once",true);boot.end();ESP.restart();}else page=10;}else if(y>=215)page=3;}
  else if(page==4){if(y>=128&&y<192)page=5;else if(y>=205)page=15;}
  else if(page==5){if(y>=128&&y<192){if(x>=160){clearCache=true;for(auto &l:listLogos){free(l.pixels);l.pixels=nullptr;l.requested=0;}}page=4;}}
  else if(page==6){if(y>=140&&y<198){scanWifi();return;}else if(y>=205)page=wifiReturnPage;}
  else if(page==7){
    if(y>=43&&y<195&&!scanning){int i=netTop+(y-43)/38;if(i<(int)nets.size()){newSSID=nets[i].name;newPass="";hidden=false;reveal=false;keyMode=0;if(nets[i].open){testWifi();return;}page=8;}}
    else if(y>=195&&y<215){if(x<65)page=6;else if(x<125)netTop=max(0,netTop-4);else if(x<195)netTop=min(max(0,(int)nets.size()-1),netTop+4);else {scanWifi();return;}}
    else if(y>=215){newSSID="";newPass="";hidden=true;keyMode=0;page=8;}
  }else if(page==8){
    String &v=hidden?newSSID:newPass;unsigned limit=hidden?32:63;
    if(y>=82&&y<190){String k=keys((y-82)/27);int left=(320-30*(int)k.length())/2;int i=(x-left)/30;if(x>=left&&i<(int)k.length()&&v.length()<limit)v+=k[i];}
    else if(y>=190&&y<215){if(x<60)keyMode=keyMode==1?0:1;else if(x<140)keyMode=keyMode==2?0:2;else if(x<200){if(v.length()<limit)v+=" ";}else if(x<255){if(v.length())v.remove(v.length()-1);}else reveal=!reveal;}
    else if(y>=215){if(x<100)page=7;else if(x>=200){if(hidden){if(newSSID.length()){hidden=false;keyMode=0;}}else{testWifi();return;}}}
  }else if(page==9&&y>=205){cancelTest();return;}
  draw();
}
// Queue payloads are ordinary byte storage, not DMA buffers. Keep the
// FreeRTOS control block internal and place payload storage in PSRAM.
QueueHandle_t radioQueue(UBaseType_t count,UBaseType_t itemSize){
 auto* control=(StaticQueue_t*)heap_caps_calloc(1,sizeof(StaticQueue_t),MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT);
 auto* storage=(uint8_t*)ps_malloc(count*itemSize);
 if(control&&storage){auto q=xQueueCreateStatic(count,itemSize,storage,control);if(q)return q;}
 free(control);free(storage);
 return xQueueCreate(count,itemSize);
}
void setup() {
  Serial.begin(115200);
  Preferences boot;boot.begin("bt-boot",false);bool enableBt=boot.getBool("once",false);boot.end();
  radioBluetoothOnly=enableBt;
  if(enableBt){
   btRing=(Frame*)ps_malloc(btRingSize*sizeof(Frame));
   if(btRing){radioBtStarted=true;btInit();}
  }
  prefs.begin("awc-radio",false);
  volume=prefs.getInt("volume",64);btVolume=volume;
  darkTheme = prefs.getBool("darkTheme", true);
  ssid=prefs.getString("ssid","");
  password=prefs.getString("password","");
  WiFi.mode(WIFI_STA);WiFi.setSleep(true);WiFi.setAutoReconnect(true);
  if(ssid.length())WiFi.begin(ssid.c_str(),password.c_str());

  btDiag("after WiFi init");
  auto cfg = M5.config();
  cfg.internal_spk = !enableBt;
  M5.begin(cfg);
  fontSmall.setPsram(true);fontMedium.setPsram(true);fontLarge.setPsram(true);
  if(!enableBt){fontSmallReady=fontSmall.loadFont(inter10);fontMediumReady=fontMedium.loadFont(inter13);fontLargeReady=fontLarge.loadFont(inter16);}
  networkMemory=ps_malloc(networkSize);
  codecMemory=ps_malloc(codecSize);
  auto speakerConfig=M5.Speaker.config();
  speakerConfig.sample_rate=48000;
  speakerConfig.task_pinned_core=1;
  M5.Speaker.config(speakerConfig);
  if(!enableBt)M5.Speaker.begin();
  output.setup();
  spectrumQueue=radioQueue(1,sizeof(SpectrumFrame));if(spectrumQueue&&!enableBt)xTaskCreatePinnedToCore(spectrumTask,"spectrum",4096,nullptr,1,nullptr,0);
  output.setMonitor(monitorPCM,nullptr);
  if(!enableBt){artCacheReady=LittleFS.begin(false);if(!artCacheReady){artCacheReady=LittleFS.begin(true);}if(artCacheReady){if(!LittleFS.exists("/art"))LittleFS.mkdir("/art");cacheStats();}}
  logoRequests=radioQueue(4,sizeof(ArtRequest));logoResults=radioQueue(4,sizeof(ArtResult));artRequests=radioQueue(1,sizeof(ArtRequest));artResults=radioQueue(1,sizeof(ArtResult));if(!enableBt)xTaskCreatePinnedToCore(artTask,"artwork",6144,nullptr,1,nullptr,0);
  metaRequests=radioQueue(1,sizeof(MetaRequest));metaResults=radioQueue(1,sizeof(MetaResult));if(!enableBt)xTaskCreatePinnedToCore(metaTask,"metadata",6144,nullptr,1,nullptr,0);
  audioCommands=radioQueue(1,sizeof(AudioCommand));
  if(!enableBt)radioWorkerReady=(xTaskCreatePinnedToCore(audioTask,"radio",12288,nullptr,2,nullptr,1)==pdPASS);
  M5.Speaker.setVolume(volume);
  if(!enableBt)M5.Speaker.tone(880, 150);
  Serial.begin(115200);
  Serial.printf("Reset reason: %d\n",(int)esp_reset_reason());
  if(!spectrumQueue||!logoRequests||!logoResults||!artRequests||!artResults||!metaRequests||!metaResults||!audioCommands){Serial.println("Queue allocation failed; stopping startup");for(;;)delay(1000);}
  btDiag("after UI and workers");
  Serial.printf("PSRAM free=%u largest=%u total=%u\n",(unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM),(unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM),(unsigned)ESP.getPsramSize());
  started=millis();draw();btDiag("after first draw");
}

M5Canvas volumeCanvas(&M5.Display);
uint16_t* volumeUnderlay=nullptr;
int volumePage=-1;
int paintedVolume=-1;
bool volumeOverlay=false,volumeDirty=false;
bool overlayArtDirty=false,overlayMetaDirty=false,overlayControlsDirty=false;
uint32_t volumeChanged=0,volumeRepeat=0;
int volumeDirection=0;
void paintVolumeOverlay(){
 if(!volumeCanvas.getBuffer()){volumeCanvas.setPsram(true);volumeCanvas.setColorDepth(16);if(!volumeCanvas.createSprite(196,60))return;}
 if(volumePage!=page||!volumeUnderlay)return;
 if(paintedVolume==volume)return;
 paintedVolume=volume;
 int percent=(volume*100+127)/255;
 volumeCanvas.fillSprite(0x2104);
 volumeCanvas.drawRoundRect(0,0,196,60,8,0x7BEF);
 volumeCanvas.setTextColor(0xffff);uiFont(volumeCanvas,2);volumeCanvas.setCursor(12,10);volumeCanvas.print("Volume");
 volumeCanvas.setCursor(138,10);volumeCanvas.print(String(percent)+"%");
 volumeCanvas.fillRoundRect(12,36,172,12,6,0x4208);
 if(percent)volumeCanvas.fillRoundRect(12,36,max(1,172*percent/100),12,6,0x045F);
 volumeCanvas.pushSprite(62,90);
}
// Validate the physical origin of each capacitive button gesture.
int touchButton=-1;
bool touchGesture=false;
void validateTouchButton(){
 int count=M5.Touch.getCount();
 if(count==0){if(!M5.BtnA.isPressed()&&!M5.BtnB.isPressed()&&!M5.BtnC.isPressed())touchGesture=false;return;}
 if(!touchGesture){
  touchGesture=true;touchButton=-1;
  if(count==1){auto raw=M5.Touch.getTouchPointRaw(0);
   if(raw.y>=240&&raw.y<280&&raw.x>=0&&raw.x<320)touchButton=min(2,(int)raw.x/107);
   Serial.printf("Touch origin: x=%d y=%d button=%d\n",(int)raw.x,(int)raw.y,touchButton);
  }
 }
 if(count>1)touchButton=-1;
}
void serviceVolume(){
 uint32_t now=millis();
 int direction=0;
 bool a=page<3&&touchButton==0&&M5.BtnA.isPressed(),b=M5.BtnB.isPressed(),c=page<3&&touchButton==2&&M5.BtnC.isPressed();
 if(b||a==c){volumeDirection=0;}
 else {
  if(a&&M5.BtnA.wasHold())direction=-1;
  else if(c&&M5.BtnC.wasHold())direction=1;
  if(direction){volumeDirection=direction;volumeRepeat=now;}
  else if(volumeDirection){
   if((volumeDirection<0&&!a)||(volumeDirection>0&&!c))volumeDirection=0;
   else if(now-volumeRepeat>=160){direction=volumeDirection;volumeRepeat=now;}
  }
 }
 if(direction){int next=constrain(volume+direction*8,0,255);if(next!=volume){volume=next;btVolume=volume;M5.Speaker.setVolume(volume);volumeDirty=true;}volumeChanged=now;if(!volumeOverlay){if(!volumeUnderlay)volumeUnderlay=(uint16_t*)ps_malloc(196*60*2);if(volumeUnderlay){M5.Display.readRect(62,90,196,60,volumeUnderlay);volumePage=page;paintedVolume=-1;overlayArtDirty=overlayMetaDirty=overlayControlsDirty=false;volumeOverlay=true;}}}
 if(volumeOverlay&&(volumePage!=page||(!volumeDirection&&now-volumeChanged>=1300))){volumeOverlay=false;if(volumePage==page&&volumeUnderlay){M5.Display.pushImage(62,90,196,60,volumeUnderlay);if(page==2){if(overlayArtDirty)drawRadioArt();if(overlayMetaDirty)drawRadioMeta();if(overlayControlsDirty)drawRadioControls();}else if(page==0&&(overlayMetaDirty||overlayControlsDirty)){drawHomeNow();}}paintedVolume=-1;}
 if(volumeDirty&&!volumeOverlay&&!playing){prefs.putInt("volume",volume);volumeDirty=false;}
}
bool settingsBack(){
 if(page<3)return false;
 if(touchButton==1&&(M5.BtnB.wasClicked()||M5.BtnB.wasHold())){if(testing)cancelTest();page=0;draw();return true;}
 if(page==3&&touchButton==2&&M5.BtnC.wasClicked()){page=15;draw();return true;}
 if(touchButton!=0||!M5.BtnA.wasClicked())return false;
 switch(page){
 case 3:page=0;break;
 case 4:case 12:case 13:page=15;break;
 case 15:page=3;break;
 case 5:page=4;break;
 case 6:page=wifiReturnPage;break;
 case 7:page=6;break;
 case 8:page=7;break;
 case 9:cancelTest();return true;
 default:page=3;break;
 }
 draw();return true;
}
void loop() {
  M5.update();
  validateTouchButton();
  if(settingsBack()){delay(10);return;}
  serviceBluetoothTest();
  static uint32_t btRefresh=0;if(page==10&&millis()-btRefresh>=1500&&!M5.Touch.getCount()){btRefresh=millis();draw();}
  serviceVolume();
  serviceListLogos();
  static unsigned shownCache=0; if(page==4&&shownCache!=cacheUsed.load()){shownCache=cacheUsed.load();draw();}
  static uint32_t lastIcons=0;
  if(millis()-lastIcons>=2000){lastIcons=millis();statusIcons();}
  
  static bool connected=false;
  if(scanning){int n=WiFi.scanComplete();if(n!=WIFI_SCAN_RUNNING){scanning=false;for(int i=0;i<n;i++){String name=WiFi.SSID(i);if(name.length())nets.push_back({name,WiFi.RSSI(i),WiFi.encryptionType(i)==WIFI_AUTH_OPEN});}WiFi.scanDelete();if(page==7)draw();}}
  if(testing){if(WiFi.status()==WL_CONNECTED&&WiFi.SSID()==newSSID){testing=false;ssid=newSSID;password=newPass;prefs.putString("ssid",ssid);prefs.putString("password",password);netMessage="Network saved";page=6;connected=false;draw();}
    else if(millis()-testStart>20000){netMessage="Connection failed";cancelTest();}
    else{auto t=M5.Touch.getDetail();if((touchButton==1&&M5.BtnB.wasHold())){cancelTest();page=0;draw();}else if(t.wasPressed()&&t.y>=205&&t.y<240)cancelTest();if(volumeOverlay)paintVolumeOverlay();delay(10);return;}}
  if(WiFi.status()==WL_CONNECTED){
    if(!connected){connected=true;loadStations();draw();}
    started=millis();
    static uint32_t lastMeta=0,lastViz=0,lastArtRetry=0;ArtResult ar;if(xQueueReceive(artResults,&ar,0)==pdTRUE){if(wantedArt==ar.path){free(artData);artData=ar.data;artSize=ar.size;loadedArt=ar.path;if(page==2){if(volumeOverlay)overlayArtDirty=true;else drawRadioArt();}}else free(ar.data);}if(playing&&!artData&&wantedArt.length()&&millis()-lastArtRetry>10000){lastArtRetry=millis();ArtRequest req={};wantedArt.toCharArray(req.path,sizeof(req.path));xQueueOverwrite(artRequests,&req);}MetaResult res;if(xQueueReceive(metaResults,&res,0)==pdTRUE&&!stations.empty()&&stations[selected]==res.station){String path=res.art[0]?String(res.art):"/api/logo/"+encoded(stations[selected]);if(path+(path.startsWith("/api/artwork/")?"?size=160":"?size=128")!=wantedArt){requestArt(path);}if(songTitle!=res.title||songArtist!=res.artist){songTitle=res.title;songArtist=res.artist;if(page==2||page==0){if(volumeOverlay)overlayMetaDirty=true;else if(page==2)drawRadioMeta();else drawHomeNow();}}}
    if(playing&&!stations.empty()&&millis()-lastMeta>=5000){lastMeta=millis();MetaRequest req={};stations[selected].toCharArray(req.station,sizeof(req.station));xQueueOverwrite(metaRequests,&req);}
    if(page==2&&!volumeOverlay&&!marqueeDone){static uint32_t lastMarquee=0;if(millis()-lastMarquee>=45){lastMarquee=millis();drawSongTitle(false);}}
    if(page==2&&millis()-lastViz>=80){lastViz=millis();static M5Canvas viz(&M5.Display);static int previous[8]={-1,-1,-1,-1,-1,-1,-1,-1};static uint32_t lastPush=0;int heights[8];bool changed=millis()-lastPush>=500;for(int i=0;i<8;i++){heights[i]=playing?bands[i].load()*40/24:0;if(heights[i]!=previous[i])changed=true;}if(changed){if(!viz.getBuffer()){viz.setPsram(true);viz.setColorDepth(16);viz.createSprite(288,40);}if(viz.getBuffer()){viz.fillSprite(darkTheme?0x1083:0xF79E);for(int i=0;i<8;i++){previous[i]=heights[i];if(heights[i])viz.fillRect(i*37,40-heights[i],29,heights[i],0x045F);}viz.pushSprite(12,172);lastPush=millis();}}}
    static int lastState=-1; int state=audioState; if(state!=lastState){lastState=state;if(state==2)radioStatus="Playing";else if(state==3){playing=false;radioStatus="Stream failed";}if(page==2||page==0){if(volumeOverlay)overlayControlsDirty=true;else if(page==2)drawRadioControls();else drawHomeNow();}}
  }else{
    if(connected){connected=false;stopRadio();radioStatus="Disconnected";if(page==0||page==2||page==6)draw();}
    if(ssid.length()&&!scanning&&millis()-started>20000){started=millis();WiFi.reconnect();}
  }
    auto t=M5.Touch.getDetail();
    if(t.wasPressed()&&t.y>=0&&t.y<240&&!M5.BtnA.isPressed()&&!M5.BtnB.isPressed()&&!M5.BtnC.isPressed())touch(t.x,t.y);
    if(page>=6){if((touchButton==1&&M5.BtnB.wasHold())){page=0;draw();}if(volumeOverlay)paintVolumeOverlay();delay(10);return;}
    if((touchButton==1&&M5.BtnB.wasHold())&&page!=0){page=0;draw();}
    if((touchButton==0&&M5.BtnA.wasClicked())){if(page==2)changeStation(-1);else if(page==1&&top>0){top=max(0,top-2);drawStationList();}}
    if((touchButton==2&&M5.BtnC.wasClicked())){if(page==2)changeStation(1);else if(page==1&&top+2<(int)stations.size()){top+=2;drawStationList();}}
    if(page==2&&(touchButton==1&&M5.BtnB.wasClicked())&&!stations.empty()&&WiFi.status()==WL_CONNECTED){bool alreadyRadio=page==2;if(playing){stopRadio();radioStatus="Stopped";}else startRadio();page=2;if(alreadyRadio)drawRadioControls();else draw();}
  if(volumeOverlay)paintVolumeOverlay();
  if(!playing)delay(10);else delay(1);
}
