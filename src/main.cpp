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
class SpeakerOutput : public AudioOutput {
  int16_t pcm[2][2048]; int slot=0, used=0; uint32_t rate=44100;
public:
  bool SetRate(int hz) override { rate=hz; return true; }
  bool begin() override { used=0; slot=0; return true; }
  bool ConsumeSample(int16_t sample[2]) override {
    if(used==2048) {
      if(M5.Speaker.isPlaying(0)) { vTaskDelay(1); return false; }
      if(!M5.Speaker.playRaw(pcm[slot],2048,rate,true,1,0)) { vTaskDelay(1); return false; }
      slot^=1; used=0;
    }
    pcm[slot][used++]=sample[0]; pcm[slot][used++]=sample[1];
    if((used & 255)==0) vTaskDelay(1);
    return true;
  }
  bool stop() override { M5.Speaker.stop(); used=0; return true; }
};
const char* server="http://192.168.8.8:8088";
std::vector<String> stations;
AudioFileSourceHTTPStream* source=nullptr;
AudioGeneratorMP3* decoder=nullptr;
SpeakerOutput output;
int selected=0, page=0, top=0, volume=64;
String radioStatus="Ready";
String encoded(const String& name) {
  String out; const char* hex="0123456789ABCDEF";
  for(unsigned char c: name) { if(isalnum(c)&&c<128 || c=='-'||c=='_'||c=='.') out+=(char)c; else {out+='%';out+=hex[c>>4];out+=hex[c&15];} }
  return out;
}
void stopAudio(){if(decoder){decoder->stop();delete decoder;decoder=nullptr;} if(source){delete source;source=nullptr;} M5.Speaker.stop();}
bool loadStations(){
  HTTPClient http; http.setTimeout(3500); http.begin(String(server)+"/api/stations");
  int code=http.GET(); stations.clear();
  if(code==200){JsonDocument doc; if(!deserializeJson(doc,http.getString())) for(JsonObject item:doc.as<JsonArray>()){const char* n=item["name"];if(n)stations.push_back(String(n));}}
  http.end(); selected=0;top=0;radioStatus=stations.empty()?"Server unavailable":"Ready";return !stations.empty();
}
QueueHandle_t audioCommands;
volatile bool playing=false;
volatile int audioState=0;
struct AudioCommand { bool play; char url[512]; };
void stopRadio(){AudioCommand c={};xQueueOverwrite(audioCommands,&c);playing=false;}
void startRadio(){
 if(stations.empty())return;
 AudioCommand c={};c.play=true;
 String url=String(server)+"/api/stations/"+encoded(stations[selected])+"/stream?codec=mp3&bitrate=128";
 url.toCharArray(c.url,sizeof(c.url));xQueueOverwrite(audioCommands,&c);playing=true;radioStatus="Connecting";
}
void audioTask(void*){
 AudioCommand c;
 for(;;){
  if(xQueueReceive(audioCommands,&c,0)==pdTRUE){
   stopAudio();audioState=0;
   if(c.play){
    audioState=1;
    Serial.println("Radio: opening HTTP stream");
    source=new AudioFileSourceHTTPStream(c.url);
    Serial.println("Radio: initializing MP3 decoder");
    decoder=new AudioGeneratorMP3();
    if(decoder->begin(source,&output)){audioState=2;Serial.println("Radio: decoder started");}
    else {stopAudio();audioState=3;}
   }
  }
  if(decoder){if(!decoder->loop()){stopAudio();audioState=3;}}
  vTaskDelay(1);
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
void draw(){
  M5.Display.fillScreen(darkTheme?0x1083:0xF79E);
  label(12,10,"GTA VI Radio",2,fg());label(262,12,"v0.5.2",1,fg());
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
  label(12,12,"GTA VI Radio v0.5.2",2,fg());
  tile(12,48,296,80,status,"Wi-Fi setup");
  label(12,144,setupMode?WiFi.softAPIP().toString():WiFi.localIP().toString(),2,fg());
  label(12,208,"Hold A: Wi-Fi setup",2,fg());
}
void changeStation(int delta){if(stations.empty())return;selected=(selected+delta+stations.size())%stations.size();startRadio();page=2;draw();}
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
  M5.Speaker.begin();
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
  WiFi.begin(ssid.c_str(),password.c_str());
  started=millis();
  screen("Connecting...");
}

void loop() {
  M5.update();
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
