#include <M5Unified.h>
#include <WiFi.h>
#include <WebServer.h>
#include <Preferences.h>

Preferences prefs;
WebServer web(80);
String ssid, password;
bool setupMode = false;
bool darkTheme = true;
String currentStatus;
unsigned long started = 0;

void screen(const String& status) {
  currentStatus = status;
  M5.Display.fillScreen(darkTheme ? 0x1083 : 0xF79E);
  M5.Display.setTextColor(darkTheme ? TFT_WHITE : TFT_BLACK);
  M5.Display.fillRoundRect(8, 8, 304, 36, 8, 0x045F);
  M5.Display.setTextColor(TFT_WHITE);
  M5.Display.setTextSize(2);
  M5.Display.setCursor(12, 15);
  M5.Display.println("GTA VI Radio v0.4");
  M5.Display.setTextColor(darkTheme ? TFT_WHITE : TFT_BLACK);
  M5.Display.setCursor(12, 65);
  M5.Display.println(status);
  M5.Display.setCursor(12, 105);
  M5.Display.println(setupMode ? WiFi.softAPIP().toString() : WiFi.localIP().toString());
  M5.Display.setCursor(12, 160);
  M5.Display.println("Hold A: Wi-Fi setup");
  M5.Display.setCursor(12, 185);
  M5.Display.println("B: Speaker test");
  M5.Display.setCursor(12, 210);
  M5.Display.println(darkTheme ? "C: Light mode" : "C: Dark mode");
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
  M5.Speaker.setVolume(64);
  M5.Speaker.tone(880, 150);
  Serial.begin(115200);
  prefs.begin("awc-radio",false);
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
  if (M5.BtnC.wasPressed()) {
    darkTheme = !darkTheme;
    prefs.putBool("darkTheme", darkTheme);
    String status = currentStatus;
    screen(status);
  }
  if (M5.BtnB.wasPressed()) M5.Speaker.tone(660, 250);
  if (M5.BtnA.wasHold() && !setupMode) { portal(); }
  if (setupMode) { web.handleClient(); delay(10); return; }
  static bool connected=false;
  if (WiFi.status()==WL_CONNECTED) {
    if (!connected) { connected=true; screen("Wi-Fi connected"); }
    started=millis();
  } else {
    if (connected) { connected=false; screen("Reconnecting..."); WiFi.reconnect(); }
    if (millis()-started>20000) portal();
  }
  delay(10);
}
