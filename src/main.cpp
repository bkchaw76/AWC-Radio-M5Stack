#include <M5Unified.h>
#include <WiFi.h>
#include <WebServer.h>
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
static constexpr int networkSize=32768, codecSize=29192;
void* networkMemory=nullptr;
void* codecMemory=nullptr;
AudioFileSourceBuffer* buffered=nullptr;
const char* server="http://192.168.8.8:8088";
std::vector<String> stations;
AudioFileSourceHTTPStream* source=nullptr;
AudioGeneratorMP3* decoder=nullptr;
AudioOutputM5Speaker output(&M5.Speaker,0);
std::atomic<unsigned> pcmPeak{0};
std::atomic<unsigned> pcmFrames{0};
std::atomic<unsigned> bands[8];
void monitorPCM(void*,const int16_t* data,size_t frames){
 unsigned peak=0;
 if(data)for(size_t i=0;i<frames*2;i++){unsigned v=abs((int)data[i]);if(v>peak)peak=v;}
 pcmPeak=peak;pcmFrames+=frames;
 // Lightweight Goertzel analysis of actual PCM, eight frequency bands.
 const float freq[8]={80,160,320,640,1250,2500,5000,10000};
 if(!data||!frames){for(auto& b:bands)b=0;return;}
 static unsigned skip=0;if(++skip%4)return;
 float rate=output.getRate();if(rate<22000)return;
 for(int b=0;b<8;b++){float c=2*cosf(6.2831853f*freq[b]/rate),q1=0,q2=0;
 for(size_t i=0;i<frames;i++){float x=(data[2*i]+data[2*i+1])*0.5f;float q=x+c*q1-q2;q2=q1;q1=q;}
 float p=sqrtf(fmaxf(0,q1*q1+q2*q2-c*q1*q2))/frames;
 bands[b]=(unsigned)fminf(24,fmaxf(0,8*log10f(1+p/20)));
 }
}
int selected=0, page=0, top=0, volume=64;
String radioStatus="Ready";
struct MetaRequest {char station[128];};
struct MetaResult {char station[128],title[128],artist[128],art[128];};
struct ArtRequest {char path[256];};
struct ArtResult {char path[256];uint8_t* data;size_t size;};
QueueHandle_t artRequests,artResults;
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
void artTask(void*){ArtRequest req;for(;;){
 if(clearCache.exchange(false))clearArtworkFiles();
 if(xQueueReceive(artRequests,&req,pdMS_TO_TICKS(250))!=pdTRUE)continue;if(!req.path[0])continue;
 String key=cacheName(req.path);uint8_t* p=nullptr;size_t n=0;
 if(artCacheReady&&LittleFS.exists(key)){File f=LittleFS.open(key,"r");if(f){n=f.size();if(n>0&&n<=524288){p=(uint8_t*)ps_malloc(n);if(p&&f.read(p,n)!=n){free(p);p=nullptr;}}f.close();if(p)Serial.println("Artwork: cache hit");}}
 if(!p){HTTPClient h;h.setTimeout(2500);h.setConnectTimeout(2000);h.useHTTP10(true);if(!h.begin(String(server)+req.path))continue;int code=h.GET(),len=h.getSize();
 if(code==200&&len>0&&len<=524288){n=len;p=(uint8_t*)ps_malloc(n);if(p&&h.getStream().readBytes(p,n)!=n){free(p);p=nullptr;}}h.end();
 if(p&&artCacheReady){trimArtCache(n);File f=LittleFS.open(key+".tmp","w");if(f){size_t written=f.write(p,n);f.close();if(written==n){if(LittleFS.exists(key))LittleFS.remove(key);if(!LittleFS.rename(key+".tmp",key))LittleFS.remove(key+".tmp");}else LittleFS.remove(key+".tmp");}}
 }
 cacheStats();
 if(p){ArtResult res={};strlcpy(res.path,req.path,sizeof(res.path));res.data=p;res.size=n;if(xQueueSend(artResults,&res,0)!=pdTRUE)free(p);}
}}
QueueHandle_t metaRequests,metaResults;
String songTitle,songArtist;
String encoded(const String& name);
void metaTask(void*){
 MetaRequest req;
 for(;;){if(xQueueReceive(metaRequests,&req,portMAX_DELAY)!=pdTRUE)continue;
 MetaResult res={};strlcpy(res.station,req.station,sizeof(res.station));
 HTTPClient h;h.setTimeout(2500);h.setConnectTimeout(2000);
 if(h.begin(String(server)+"/api/stations/"+encoded(String(req.station))+"/now")){
 if(h.GET()==200){JsonDocument doc;if(!deserializeJson(doc,h.getString())){
 strlcpy(res.title,doc["title"]|"",sizeof(res.title));strlcpy(res.artist,doc["artist"]|"",sizeof(res.artist));strlcpy(res.art,doc["artwork"]|"",sizeof(res.art));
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
std::atomic<bool> playing{false};
std::atomic<int> audioState{0};
struct AudioCommand { bool play; char url[512]; };
void stopRadio(){AudioCommand c={};xQueueOverwrite(audioCommands,&c);playing=false;}
int lastRadioStation=-1;
void startRadio(){
 if(stations.empty())return;
 if(lastRadioStation!=selected){songTitle="";songArtist="";requestArt("/api/logo/"+encoded(stations[selected]));lastRadioStation=selected;}MetaRequest req={};stations[selected].toCharArray(req.station,sizeof(req.station));xQueueOverwrite(metaRequests,&req);
 AudioCommand c={};c.play=true;
 String url=String(server)+"/api/stations/"+encoded(stations[selected])+"/stream?codec=mp3&bitrate=128";
 url.toCharArray(c.url,sizeof(c.url));xQueueOverwrite(audioCommands,&c);playing=true;audioState=1;radioStatus="Connecting";
}
void audioTask(void*){
 AudioCommand c;
 uint32_t frames=0, lastLog=0;
 for(;;){
  vTaskDelay(1);
  if(xQueueReceive(audioCommands,&c,0)==pdTRUE){
   stopAudio();audioState=c.play?1:0;
   if(c.play){
    audioState=1;
    if(!networkMemory||!codecMemory){audioState=3;continue;}
    Serial.println("Radio: opening HTTP stream");
    source=new AudioFileSourceHTTPStream();
    source->useHTTP10(); // Request close-delimited MP3, not HTTP/1.1 chunk framing.
    if(!source->open(c.url)){stopAudio();audioState=3;continue;}
    buffered=new AudioFileSourceBuffer(source,networkMemory,networkSize);
    uint8_t dummy=0;buffered->read(&dummy,0);
    uint32_t start=millis();
    while(buffered->getFillLevel()<networkSize*3/4 && millis()-start<3000 && !uxQueueMessagesWaiting(audioCommands)){
      buffered->loop();vTaskDelay(1);
    }
    if(uxQueueMessagesWaiting(audioCommands))continue;
    decoder=new AudioGeneratorMP3(codecMemory,codecSize);
    frames=output.getFrames();
    if(!decoder->begin(buffered,&output)){stopAudio();audioState=3;}
   }
  }
  if(decoder){
   if(millis()-lastLog>=2000){lastLog=millis();Serial.printf("Audio: bytes=%lu buffer=%lu frames=%u rate=%lu peak=%u volume=%d\n",(unsigned long)source->getPos(),(unsigned long)buffered->getFillLevel(),pcmFrames.load(),(unsigned long)output.getRate(),pcmPeak.load(),M5.Speaker.getVolume());}
   if(!decoder->loop()){stopAudio();if(!uxQueueMessagesWaiting(audioCommands))audioState=3;}
   else if(output.getFrames()!=frames)audioState=2;
  }
 }
}
Preferences prefs;
WebServer web(80);
String ssid, password;
bool setupMode = false;
bool darkTheme = true;
String currentStatus;
unsigned long started = 0;

void portal();
uint16_t fg(){return darkTheme?TFT_WHITE:0x1083;}
uint16_t panel(){return darkTheme?0x2128:0xE71C;}
void label(int x,int y,const String& text,int size=2,uint16_t color=0xffff){
  M5.Display.setTextSize(size);M5.Display.setTextColor(color);M5.Display.setCursor(x,y);M5.Display.print(text);
}
void tile(int x,int y,int w,int h,const String& title,const String& sub){
  M5.Display.fillRoundRect(x,y,w,h,10,panel());label(x+10,y+12,title,2,fg());label(x+10,y+h-19,sub,1,fg());
}
void statusIcons(){
  auto& d=M5.Display;
  uint16_t bg=darkTheme?0x1083:0xF79E;
  uint16_t muted=darkTheme?0x52AA:0xBDF7;
  d.fillRect(177,5,143,29,bg);
  bool connected=WiFi.status()==WL_CONNECTED;
  int rssi=connected?WiFi.RSSI():-100;
  int bars=!connected?0:rssi>=-55?4:rssi>=-67?3:rssi>=-78?2:1;
  for(int i=0;i<4;i++){int h=4+i*4;d.fillRoundRect(181+i*5,25-h,4,h,1,i<bars?0x045F:muted);}
  if(!connected){d.drawLine(180,8,201,27,0xF800);}
  int level=M5.Power.getBatteryLevel();
  bool charging=M5.Power.isCharging();
  uint16_t batteryColor=charging?0x05E0:level>=0&&level<=20?0xF800:fg();
  d.drawRoundRect(230,10,27,14,3,fg());
  d.fillRect(257,14,2,6,fg());
  if(level>=0){int w=constrain(level,0,100)*21/100;if(w)d.fillRect(233,13,w,8,batteryColor);}
  if(charging){
    // Center the charging bolt over the battery, with a contrasting outline.
    d.fillTriangle(245,8,237,18,245,18,0x0000);
    d.fillTriangle(241,26,250,15,241,15,0x0000);
    d.fillTriangle(244,10,239,17,244,17,0xFFE0);
    d.fillTriangle(242,24,248,16,242,16,0xFFE0);
  }
  label(264,12,level<0?"--%":String(constrain(level,0,100))+"%",1,fg());
}
void drawRadioArt(){
    M5.Display.fillRoundRect(12,48,116,116,8,panel());
    M5.Display.drawCircle(70,101,34,0x6473);
    M5.Display.drawCircle(70,101,13,0x045F);
    M5.Display.fillCircle(70,101,3,fg());
    label(28,149,"GTA VI RADIO",1,fg());
    if(artData&&artSize){if(loadedArt.startsWith("/api/artwork/"))M5.Display.drawJpg(artData,artSize,12,48,116,116,0,0,0.0f,0.0f);else M5.Display.drawPng(artData,artSize,12,48,116,116,0,0,0.0f,0.0f);}
}
void drawRadioMeta(){
    M5.Display.fillRect(138,46,182,96,darkTheme?0x1083:0xF79E);
    label(140,48,"LIVE RADIO",1,0x045F);
    String name=stations.empty()?"No stations":stations[selected];
    label(140,65,name.substring(0,14),2,fg());
    label(140,83,name.substring(min(14,(int)name.length()),28),2,fg());
    label(140,108,songTitle.substring(0,27),1,fg());
    label(140,122,songArtist.substring(0,27),1,fg());
}
void drawRadioControls(){
    M5.Display.fillRect(138,143,182,18,darkTheme?0x1083:0xF79E);
    M5.Display.fillRect(0,218,320,22,darkTheme?0x1083:0xF79E);
    label(140,145,radioStatus,1,fg());
    label(12,222,"Previous",1,fg());label(132,222,playing?"Stop":"Play",1,fg());label(270,222,"Next",1,fg());
}
int wifiReturnPage=0;
void draw(){
  M5.Display.fillScreen(darkTheme?0x1083:0xF79E);
  label(12,10,"GTA VI Radio",2,fg());statusIcons();
  M5.Display.drawFastHLine(12,35,296,0x045F);
  if(page==0){
    tile(12,48,144,80,"Radio",String(stations.size())+" stations");
    tile(164,48,144,80,"Now Playing",radioStatus);
    tile(12,136,144,80,"Settings","Appearance / audio");
    tile(164,136,144,80,"Wi-Fi",WiFi.localIP().toString());
  }else if(page==1){
    for(int i=0;i<4 && top+i<(int)stations.size();i++){int k=top+i;tile(12,43+i*40,296,36,stations[k].substring(0,23),"");}
    label(12,213,"Back",2,fg());label(128,213,"Up",2,fg());label(242,213,"Down",2,fg());
  }else if(page==2){
    drawRadioArt();drawRadioMeta();drawRadioControls();
  }else if(page==3){
    tile(12,44,296,44,darkTheme?"Theme: Dark":"Theme: Light","Tap to change");
    tile(12,96,144,48,"Vol -",String(volume));tile(164,96,144,48,"Vol +",String(volume));
    tile(12,152,144,48,"Speaker test","");tile(164,152,144,48,"Wi-Fi","Network settings");label(12,216,"Back",2,fg());label(170,216,"Cache >",2,fg());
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
    tile(12,140,296,58,"Change Wi-Fi network","Configure another access point");label(12,216,"Back",2,fg());
  }
}
void screen(const String& status) {
  currentStatus=status;
  if(status=="Wi-Fi connected"){draw();return;}
  M5.Display.fillScreen(darkTheme?0x1083:0xF79E);
  label(12,10,"GTA VI Radio",2,fg());statusIcons();
  tile(12,48,296,80,status,"Wi-Fi setup");
  label(12,144,setupMode?WiFi.softAPIP().toString():WiFi.localIP().toString(),2,fg());
  if(setupMode){label(12,174,"Connect to setup hotspot",1,fg());label(12,190,"Password: awcsetup123",1,fg());label(12,216,"Cancel / Back (B)",2,fg());}else label(12,208,"Wi-Fi setup",2,fg());
}
void changeStation(int delta){if(stations.empty())return;selected=(selected+delta+(int)stations.size())%(int)stations.size();startRadio();page=2;draw();}
void touch(int x,int y){
  if(page==0){if(y>=48&&y<128){page=x<160?1:2;}else if(y>=136&&y<216){if(x<160)page=3;else {wifiReturnPage=0;page=6;}}}
  else if(page==1){if(y>=43&&y<203){int k=top+(y-43)/40;if(k<(int)stations.size()){selected=k;startRadio();page=2;}}else if(y>=205){if(x<100)page=0;else if(x<220)top=max(0,top-4);else top=min(max(0,(int)stations.size()-1),top+4);}}
  else if(page==2){return;}
  else if(page==3){if(y>=44&&y<88){darkTheme=!darkTheme;prefs.putBool("darkTheme",darkTheme);}else if(y>=96&&y<144){volume=constrain(volume+(x<160?-16:16),0,255);M5.Speaker.setVolume(volume);prefs.putInt("volume",volume);}else if(y>=152&&y<200){if(x>=160){wifiReturnPage=3;page=6;}else if(!playing)M5.Speaker.tone(660,250);}else if(y>=205)page=x>=160?4:0;}
  else if(page==4){if(y>=128&&y<192)page=5;else if(y>=205)page=3;}
  else if(page==5){if(y>=128&&y<192){if(x>=160)clearCache=true;page=4;}}
  else if(page==6){if(y>=140&&y<198){stopRadio();portal();return;}else if(y>=205)page=wifiReturnPage;}
  draw();
}
void portal() {
  setupMode = true;
  WiFi.mode(WIFI_AP_STA);
  if (!WiFi.softAP("GTAVI-Radio-Setup", "awcsetup123")) {
    screen("AP failed");
    return;
  }
  web.on("/", HTTP_GET, [](){
    int n = WiFi.scanNetworks(false, false);
    String html = "<meta name='viewport' content='width=device-width,initial-scale=1'><style>body{background:#10141b;color:white;font:16px system-ui;padding:20px}input,select,button{box-sizing:border-box;width:100%;padding:14px;margin:8px 0 16px;border-radius:9px;border:1px solid #536070;font:inherit}button{background:#1678df;color:white}a{color:#69b7ff}</style><h1>GTA VI Radio Wi-Fi</h1><label>Nearby networks</label><select onchange='document.getElementById(\"ssid\").value=this.value'><option value=''>Select a network</option>";
    for(int i=0;i<n;i++){
      String name=WiFi.SSID(i);
      name.replace("&","&amp;"); name.replace("<","&lt;"); name.replace(">","&gt;"); name.replace("\"","&quot;"); name.replace("'","&#39;");
      html += "<option value='"+name+"'>"+name+" ("+String(WiFi.RSSI(i))+" dBm)</option>";
    }
    WiFi.scanDelete();
    html += "</select><a href='/'>Rescan networks</a><form method='post' action='/save'><p>Network name (or hidden SSID)<input id='ssid' name='ssid' required maxlength='32'>Password<input name='password' type='password' maxlength='63'><button>Save and restart</button></form>";
    web.send(200,"text/html",html);
  });
  web.on("/save", HTTP_POST, [](){
    String s = web.arg("ssid"), p = web.arg("password");
    if (!s.length() || s.length()>32 || p.length()>63) { web.send(400,"text/plain","Invalid credentials"); return; }
    prefs.putString("ssid",s); prefs.putString("password",p);
    web.send(200,"text/plain","Saved. Restarting.");
    delay(500); ESP.restart();
  });
  web.begin();
  screen("GTAVI-Radio-Setup");
}

void setup() {
  auto cfg = M5.config();
  cfg.internal_spk = true;
  M5.begin(cfg);
  networkMemory=malloc(networkSize);
  codecMemory=malloc(codecSize);
  auto speakerConfig=M5.Speaker.config();
  speakerConfig.sample_rate=48000;
  speakerConfig.task_pinned_core=1;
  M5.Speaker.config(speakerConfig);
  M5.Speaker.begin();
  output.setup();
  output.setMonitor(monitorPCM,nullptr);
  artCacheReady=LittleFS.begin(false);if(!artCacheReady){artCacheReady=LittleFS.begin(true);}if(artCacheReady){if(!LittleFS.exists("/art"))LittleFS.mkdir("/art");cacheStats();}
  artRequests=xQueueCreate(1,sizeof(ArtRequest));artResults=xQueueCreate(1,sizeof(ArtResult));xTaskCreatePinnedToCore(artTask,"artwork",8192,nullptr,1,nullptr,0);
  metaRequests=xQueueCreate(1,sizeof(MetaRequest));metaResults=xQueueCreate(1,sizeof(MetaResult));xTaskCreatePinnedToCore(metaTask,"metadata",8192,nullptr,1,nullptr,0);
  audioCommands=xQueueCreate(1,sizeof(AudioCommand));
  xTaskCreatePinnedToCore(audioTask,"radio",16384,nullptr,1,nullptr,1);
  M5.Speaker.setVolume(64);
  M5.Speaker.tone(880, 150);
  Serial.begin(115200);
  prefs.begin("awc-radio",false);
  volume=prefs.getInt("volume",64); M5.Speaker.setVolume(volume);
  darkTheme = prefs.getBool("darkTheme", true);
  ssid=prefs.getString("ssid","");
  password=prefs.getString("password","");
  if (ssid.isEmpty()) { portal(); return; }
  WiFi.mode(WIFI_STA);
  WiFi.setSleep(false);
  WiFi.begin(ssid.c_str(),password.c_str());
  started=millis();
  screen("Connecting...");
}

void loop() {
  M5.update();
  static unsigned shownCache=0; if(page==4&&shownCache!=cacheUsed.load()){shownCache=cacheUsed.load();draw();}
  static uint32_t lastIcons=0;
  if(millis()-lastIcons>=2000){lastIcons=millis();statusIcons();}
  
  static bool connected=false;
  if(setupMode){
    auto t=M5.Touch.getDetail();
    if(M5.BtnB.wasClicked()||(t.wasPressed()&&t.y>=208&&t.y<240)){
      web.stop();WiFi.softAPdisconnect(true);WiFi.mode(WIFI_STA);WiFi.setSleep(false);
      setupMode=false;connected=false;page=ssid.length()?6:0;started=millis();
      if(ssid.length()){WiFi.begin(ssid.c_str(),password.c_str());screen("Connecting...");}
      else {screen("No saved Wi-Fi");}
      return;
    }
    web.handleClient();delay(10);return;
  }
  if(WiFi.status()==WL_CONNECTED){
    if(!connected){connected=true;loadStations();screen("Wi-Fi connected");}
    started=millis();
    static uint32_t lastMeta=0,lastViz=0,lastArtRetry=0;ArtResult ar;if(xQueueReceive(artResults,&ar,0)==pdTRUE){if(wantedArt==ar.path){free(artData);artData=ar.data;artSize=ar.size;loadedArt=ar.path;if(page==2)drawRadioArt();}else free(ar.data);}if(playing&&!artData&&wantedArt.length()&&millis()-lastArtRetry>10000){lastArtRetry=millis();ArtRequest req={};wantedArt.toCharArray(req.path,sizeof(req.path));xQueueOverwrite(artRequests,&req);}MetaResult res;if(xQueueReceive(metaResults,&res,0)==pdTRUE&&!stations.empty()&&stations[selected]==res.station){String path=res.art[0]?String(res.art):"/api/logo/"+encoded(stations[selected]);if(path+(path.startsWith("/api/artwork/")?"?size=160":"?size=128")!=wantedArt){requestArt(path);}if(songTitle!=res.title||songArtist!=res.artist){songTitle=res.title;songArtist=res.artist;if(page==2)drawRadioMeta();}}
    if(playing&&!stations.empty()&&millis()-lastMeta>=5000){lastMeta=millis();MetaRequest req={};stations[selected].toCharArray(req.station,sizeof(req.station));xQueueOverwrite(metaRequests,&req);}
    if(page==2&&millis()-lastViz>=80){lastViz=millis();for(int i=0;i<8;i++){int h=playing?bands[i].load()*40/24:0;M5.Display.fillRect(12+i*37,172,29,40,darkTheme?0x1083:0xF79E);if(h)M5.Display.fillRect(12+i*37,212-h,29,h,0x045F);}}
    static int lastState=-1; int state=audioState; if(state!=lastState){lastState=state;if(state==2)radioStatus="Playing";else if(state==3){playing=false;radioStatus="Stream failed";}if(page==2)drawRadioControls();}
    auto t=M5.Touch.getDetail();
    if(t.wasPressed()&&t.y<240)touch(t.x,t.y);
    if(M5.BtnA.wasHold()){volume=constrain(volume-16,0,255);M5.Speaker.setVolume(volume);prefs.putInt("volume",volume);if(page==3)draw();}
    if(M5.BtnC.wasHold()){volume=constrain(volume+16,0,255);M5.Speaker.setVolume(volume);prefs.putInt("volume",volume);if(page==3)draw();}
    if(M5.BtnB.wasHold()){page=0;draw();}
    if(M5.BtnA.wasClicked())changeStation(-1);
    if(M5.BtnC.wasClicked())changeStation(1);
    if(M5.BtnB.wasClicked()){bool alreadyRadio=page==2;if(playing){stopRadio();radioStatus="Stopped";}else startRadio();page=2;if(alreadyRadio)drawRadioControls();else draw();}
  }else{
    if(connected){connected=false;stopRadio();screen("Reconnecting...");WiFi.reconnect();}
    if(millis()-started>20000&&currentStatus!="No saved Wi-Fi")portal();
    if(currentStatus=="No saved Wi-Fi"){auto t=M5.Touch.getDetail();if(M5.BtnB.wasClicked()||(t.wasPressed()&&t.y>=205&&t.y<240))portal();}
  }
  if(!playing)delay(10);else delay(1);
}
