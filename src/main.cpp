#include <Arduino.h>
#include <WiFi.h>
#include <Preferences.h>
#include "AudioTools.h"
#include "AudioTools/Communication/AudioHttp.h"
#include "AudioTools/Communication/AudioHttp.h"
#include "AudioTools/AudioCodecs/CodecMP3Helix.h"
#include "AudioTools/Communication/A2DPStream.h"

URLStream url;
A2DPStream a2dp;
MP3DecoderHelix mp3;
EncodedAudioStream decoder(&a2dp, &mp3);
BufferedStream buffered(64 * 1024, url);
StreamCopy copier(decoder, buffered);
bool ready=false;
void setup(){
 Serial.begin(115200);
 delay(1500);
 Serial.println("AudioTools StreamCopy experiment 03");
 Preferences p;
 p.begin("awc-radio",true);
 String ssid=p.getString("ssid",""), password=p.getString("password","");
 p.end();
 if(ssid.isEmpty()){Serial.println("No saved WiFi");return;}
 WiFi.mode(WIFI_STA);
 WiFi.begin(ssid.c_str(),password.c_str());
 uint32_t start=millis();
 while(WiFi.status()!=WL_CONNECTED && millis()-start<20000)delay(200);
 if(WiFi.status()!=WL_CONNECTED){Serial.println("WiFi failed");return;}
 Serial.println("WiFi connected");
 auto cfg=a2dp.defaultConfig(TX_MODE);
 cfg.name="VAPPEBY Portable";
 a2dp.begin(cfg);
 url.begin("http://192.168.8.8:8088/api/stations/Emotion%2098.3/stream?codec=mp3&bitrate=128","audio/mpeg");
 decoder.begin();
 ready=true;
}
void loop(){
 static uint32_t last=0,bytes=0;
 if(ready)bytes+=copier.copy();
 if(millis()-last>=1000){
 last=millis();
 Serial.printf("Copied bytes/s=%u heap=%u RSSI=%d\n",bytes,ESP.getFreeHeap(),WiFi.RSSI());
 bytes=0;
 }
 delay(1);
}
