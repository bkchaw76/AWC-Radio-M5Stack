#include <Arduino.h>
#include <WiFi.h>
#include <Preferences.h>
#include <esp_heap_caps.h>
#include "AudioTools.h"
#include "AudioTools/Communication/AudioHttp.h"
#include "AudioTools/AudioCodecs/CodecMP3Helix.h"
#include "AudioTools/Communication/A2DPStream.h"

static StreamCopy* copier=nullptr;
static void mem(const char* stage){
 Serial.printf("[%s] internal free=%u largest=%u PSRAM free=%u largest=%u\n",stage,
 (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT),
 (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT),
 (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM),
 (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM));
 Serial.flush();
}
void setup(){
 Serial.begin(115200);
 AudioLogger::instance().begin(Serial, AudioLogger::Debug);
 Serial.println("AudioTools StreamCopy experiment 09");
 Serial.flush();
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
 mem("before URLStream constructor");
 static WiFiClient httpClient;
 httpClient.setTimeout(5000);
 static URLStream url(httpClient);
 url.setTimeout(5000);
 mem("after URLStream constructor");
 static MP3DecoderHelix mp3;
 mem("after Helix constructor");
 static EncodedAudioStream decoder(&a2dp,&mp3);
 mem("after decoder constructor");
 static BufferedStream buffered(65536,url);
 mem("after 64KiB buffer constructor");
 static StreamCopy copy(decoder,buffered);
 mem("after copier constructor");
 url.setPowerSave(true);
 mem("before A2DP begin");
 a2dp.begin(cfg);
 mem("after A2DP begin");
 WiFi.setSleep(true);
 Serial.printf("WiFi IP=%s RSSI=%d\n",WiFi.localIP().toString().c_str(),WiFi.RSSI());
 Serial.println("[TCP] probing 192.168.8.8:8088"); Serial.flush();
 WiFiClient probe;
 bool reachable=probe.connect(IPAddress(192,168,8,8),8088,4000);
 Serial.printf("[TCP] connected=%d\n",reachable); Serial.flush();
 if(!reachable){probe.stop();return;}
 probe.print("GET /api/stations/Emotion%2098.3/stream?codec=mp3&bitrate=128 HTTP/1.1\r\n"
             "Host: 192.168.8.8:8088\r\n"
             "User-Agent: curl/8.0\r\n"
             "Accept: */*\r\n"
             "Connection: close\r\n\r\n");
 Serial.println("[RAW HTTP] response:");
 uint32_t deadline=millis()+8000;
 String headers;
 headers.reserve(2048);
 while((int32_t)(millis()-deadline)<0 && headers.length()<4096){
   if(probe.available()){
     headers+=(char)probe.read();
     if(headers.endsWith("\r\n\r\n"))break;
   }else{if(!probe.connected())break;delay(5);}
 }
 Serial.print(headers);
 if(!headers.startsWith("HTTP/1.1 200") && !headers.startsWith("HTTP/1.0 200")){
   unsigned count=0; uint32_t t=millis();
   while(millis()-t<2000 && count<1024){
     if(probe.available()){Serial.write(probe.read());count++;}
     else{if(!probe.connected())break;delay(5);}
   }
 }
 Serial.println("\n[RAW HTTP] end");
 probe.stop();
 delay(500);
 mem("before URL begin (WiFi power save enabled)");
 url.setOnConnectCallback([](HttpRequest&, Url&, HttpRequestHeader& header){
   header.put("User-Agent","curl/8.0");
   header.put("Accept","*/*");
   header.put("Host","192.168.8.8:8088");
   header.put("Connection","close");
 });
 Serial.println("[URLStream] applying curl-style request headers");
 bool opened=url.begin("http://192.168.8.8:8088/api/stations/Emotion%2098.3/stream?codec=mp3&bitrate=128","*/*");
 Serial.printf("URL begin result=%d\n",opened);
 if(!opened)return;
 mem("after URL begin");
 decoder.begin();
 mem("after decoder begin");
 copier=&copy;
}
void loop(){
 static uint32_t last=0,bytes=0;
 if(copier)bytes+=copier->copy();
 if(millis()-last>=1000){
 last=millis();
 Serial.printf("Copied bytes/s=%u RSSI=%d\n",bytes,WiFi.RSSI());
 mem("runtime");
 bytes=0;
 }
 delay(1);
}
