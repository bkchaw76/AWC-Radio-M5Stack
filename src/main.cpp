#include <M5Unified.h>
#include <WiFi.h>
#include <WebServer.h>
#include <Preferences.h>

Preferences prefs;
WebServer web(80);
String ssid, password;
bool setupMode = false;
unsigned long started = 0;

void screen(const String& status) {
  M5.Display.fillScreen(TFT_BLACK);
  M5.Display.setTextColor(TFT_WHITE);
  M5.Display.setTextSize(2);
  M5.Display.setCursor(12, 15);
  M5.Display.println("AWC Radio");
  M5.Display.setCursor(12, 65);
  M5.Display.println(status);
  M5.Display.setCursor(12, 140);
  M5.Display.println(setupMode ? WiFi.softAPIP().toString() : WiFi.localIP().toString());
  M5.Display.setCursor(12, 210);
  M5.Display.println("Hold A: Wi-Fi setup");
  M5.Display.setCursor(12, 185);
  M5.Display.println("B: Speaker test");
}

void portal() {
  setupMode = true;
  WiFi.mode(WIFI_AP);
  if (!WiFi.softAP("AWC-Radio-Setup", "awcsetup123")) {
    screen("AP failed");
    return;
  }
  web.on("/", HTTP_GET, [](){
    web.send(200, "text/html", "<meta name='viewport' content='width=device-width,initial-scale=1'><h1>AWC Radio Wi-Fi</h1><form method='post' action='/save'>SSID <input name='ssid' required maxlength='32'><p>Password <input name='password' type='password' maxlength='63'><p><button>Save and restart</button></form>");
  });
  web.on("/save", HTTP_POST, [](){
    String s = web.arg("ssid"), p = web.arg("password");
    if (!s.length() || s.length()>32 || p.length()>63) { web.send(400,"text/plain","Invalid credentials"); return; }
    prefs.putString("ssid",s); prefs.putString("password",p);
    web.send(200,"text/plain","Saved. Restarting.");
    delay(500); ESP.restart();
  });
  web.begin();
  screen("AWC-Radio-Setup");
}

void setup() {
  auto cfg = M5.config();
  cfg.internal_spk = true;
  M5.begin(cfg);
  M5.Speaker.begin();
  M5.Speaker.setVolume(64);
  M5.Speaker.tone(880, 150);
  Serial.begin(115200);
  M5.Display.setRotation(1);
  prefs.begin("awc-radio",false);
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
