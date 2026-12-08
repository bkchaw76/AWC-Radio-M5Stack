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
void monitorPCM(void*,const int16_t* data,size_t frames){
 unsigned peak=0;
 if(data)for(size_t i=0;i<frames*2;i++){unsigned v=abs((int)data[i]);if(v>peak)peak=v;}
 pcmPeak=peak;pcmFrames+=frames;
}
int selected=0, page=0, top=0, volume=64;
String radioStatus="Ready";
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
  http.end(); selected=0;top=0;stations.push_back("Radio Paradise (TEST)");radioStatus="Ready";return true;
}
QueueHandle_t audioCommands;
std::atomic<bool> playing{false};
std::atomic<int> audioState{0};
struct AudioCommand { bool play; char url[512]; };
void stopRadio(){AudioCommand c={};xQueueOverwrite(audioCommands,&c);playing=false;}
void startRadio(){
 if(stations.empty())return;
 AudioCommand c={};c.play=true;
 String url=stations[selected]=="Radio Paradise (TEST)" ? String("http://stream.radioparadise.com/mp3-128") : String(server)+"/api/stations/"+encoded(stations[selected])+"/stream?codec=mp3&bitrate=128";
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
    d.fillTriangle(219,7,212,17,219,17,0xFD20);
    d.fillTriangle(216,26,223,15,216,15,0xFD20);
  }
  label(264,12,level<0?"--%":String(constrain(level,0,100))+"%",1,fg());
}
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
    M5.Display.fillRoundRect(12,48,296,88,12,panel());
    label(24,60,"LIVE RADIO",1,fg());label(24,84,stations.empty()?"No stations":stations[selected].substring(0,23),2,fg());
    label(24,111,radioStatus,1,fg());
    tile(12,148,92,54,"Prev","");tile(114,148,92,54,playing?"Stop":"Play","");tile(216,148,92,54,"Next","");
    label(12,216,"Back",2,fg());
  }else if(page==3){
    tile(12,44,296,44,darkTheme?"Theme: Dark":"Theme: Light","Tap to change");
    tile(12,96,144,48,"Vol -",String(volume));tile(164,96,144,48,"Vol +",String(volume));
    tile(12,152,296,48,"Speaker test","");label(12,216,"Back",2,fg());
  }
}
void screen(const String& status) {
  currentStatus=status;
  if(status=="Wi-Fi connected"){draw();return;}
  M5.Display.fillScreen(darkTheme?0x1083:0xF79E);
  label(12,10,"GTA VI Radio",2,fg());statusIcons();
  tile(12,48,296,80,status,"Wi-Fi setup");
  label(12,144,setupMode?WiFi.softAPIP().toString():WiFi.localIP().toString(),2,fg());
  label(12,208,"Hold A: Wi-Fi setup",2,fg());
}
void changeStation(int delta){if(stations.empty())return;selected=(selected+delta+(int)stations.size())%(int)stations.size();startRadio();page=2;draw();}
void touch(int x,int y){
  if(page==0){if(y>=48&&y<128){page=x<160?1:2;}else if(y>=136&&y<216){if(x<160)page=3;else {stopRadio();portal();return;}}}
  else if(page==1){if(y>=43&&y<203){int k=top+(y-43)/40;if(k<(int)stations.size()){selected=k;startRadio();page=2;}}else if(y>=205){if(x<100)page=0;else if(x<220)top=max(0,top-4);else top=min(max(0,(int)stations.size()-1),top+4);}}
  else if(page==2){if(y>=148&&y<202){if(x<110){changeStation(-1);return;}if(x>210){changeStation(1);return;}if(playing){stopRadio();radioStatus="Stopped";}else startRadio();}else if(y>=205)page=0;}
  else if(page==3){if(y>=44&&y<88){darkTheme=!darkTheme;prefs.putBool("darkTheme",darkTheme);}else if(y>=96&&y<144){volume=constrain(volume+(x<160?-16:16),0,255);M5.Speaker.setVolume(volume);prefs.putInt("volume",volume);}else if(y>=152&&y<200&&!playing)M5.Speaker.tone(660,250);else if(y>=205)page=0;}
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
  static uint32_t lastIcons=0;
  if(millis()-lastIcons>=2000){lastIcons=millis();statusIcons();if(!setupMode&&page==2&&WiFi.status()==WL_CONNECTED){M5.Display.fillRect(160,110,140,18,panel());label(164,111,"PCM "+String(pcmPeak.load()),1,fg());}}
  if(M5.BtnA.wasHold()&&!setupMode){stopRadio();portal();}
  if(setupMode){web.handleClient();delay(10);return;}
  static bool connected=false;
  if(WiFi.status()==WL_CONNECTED){
    if(!connected){connected=true;loadStations();screen("Wi-Fi connected");}
    started=millis();
    static int lastState=-1; int state=audioState; if(state!=lastState){lastState=state;if(state==2)radioStatus="Playing";else if(state==3){playing=false;radioStatus="Stream failed";}if(page==2)draw();}
    auto t=M5.Touch.getDetail();
    if(t.wasPressed()&&t.y<240)touch(t.x,t.y);
    if(M5.BtnA.wasClicked())changeStation(-1);
    if(M5.BtnC.wasClicked())changeStation(1);
    if(M5.BtnB.wasClicked()){if(playing){stopRadio();radioStatus="Stopped";}else startRadio();page=2;draw();}
  }else{
    if(connected){connected=false;stopRadio();screen("Reconnecting...");WiFi.reconnect();}
    if(millis()-started>20000)portal();
  }
  if(!playing)delay(10);else delay(1);
}
