#include <Arduino.h>
#include <atomic>
#include <algorithm>
#include <cstring>
#include <WiFi.h>
#include <HTTPClient.h>
#include <Preferences.h>
#include <ArduinoJson.h>
#include <AudioFileSourceHTTPStream.h>
#include <AudioFileSourceBuffer.h>
#include <AudioGeneratorMP3.h>
#include <AudioOutput.h>
#include <esp_heap_caps.h>
/*
  Streaming of sound data with Bluetooth to other Bluetooth device.
  We can build a list of available devices and connect to a specific one,
  or connnect to the closest device.
  
  Copyright (C) 2020 Phil Schatzmann
  This program is free software: you can redistribute it and/or modify
  it under the terms of the GNU General Public License as published by
  the Free Software Foundation, either version 3 of the License, or
  (at your option) any later version.
  This program is distributed in the hope that it will be useful,
  but WITHOUT ANY WARRANTY; without even the implied warranty of
  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
  GNU General Public License for more details.
  You should have received a copy of the GNU General Public License
  along with this program.  If not, see <http://www.gnu.org/licenses/>.
*/
#include "BluetoothA2DPSource.h"
#include <math.h> 

#define c3_frequency  130.81

BluetoothA2DPSource a2dp_source;

// The supported audio codec in ESP32 A2DP is SBC. SBC audio stream is encoded
// from PCM data normally formatted as 44.1kHz sampling rate, two-channel 16-bit sample data
static constexpr uint32_t ringSize=262144;
static constexpr uint32_t PREFILL=131072;
static Frame* pcmRing=nullptr;
static std::atomic<uint32_t> flushRequest{0},flushAck{0},loopMaxUs{0},workerTick{0};
static constexpr uint32_t NET_SIZE=262144;
static std::atomic<uint32_t> wr{0},rd{0},btCallbacks{0},btFrames{0},underruns{0},silentFrames{0};
static std::atomic<int> btAudioState{-1};
static std::atomic<bool> prefilled{false};
void audioStateChanged(esp_a2d_audio_state_t state,void*){btAudioState.store((int)state);}
int32_t get_data_frames(Frame* frame,int32_t count){
 if(count<=0 || !frame)return 0;
 uint32_t req=flushRequest.load(std::memory_order_acquire);
 if(req!=flushAck.load(std::memory_order_relaxed)){
  rd.store(wr.load(std::memory_order_acquire),std::memory_order_release);
  prefilled.store(false,std::memory_order_relaxed);
  flushAck.store(req,std::memory_order_release);
 }
 uint32_t r=rd.load(std::memory_order_relaxed);
 uint32_t avail=wr.load(std::memory_order_acquire)-r;
 bool play=prefilled.load(std::memory_order_relaxed);
 if(!play && avail>=PREFILL){play=true;prefilled.store(true,std::memory_order_relaxed);}
 uint32_t n=play?std::min<uint32_t>(avail,(uint32_t)count):0;
 if(n){
  uint32_t i0=r&(ringSize-1),first=std::min<uint32_t>(n,ringSize-i0);
  memcpy(frame,pcmRing+i0,first*sizeof(Frame));
  if(n>first)memcpy(frame+first,pcmRing,(n-first)*sizeof(Frame));
 }
 if(n<(uint32_t)count){
  memset(frame+n,0,((uint32_t)count-n)*sizeof(Frame));
  silentFrames.fetch_add((uint32_t)count-n,std::memory_order_relaxed);
  if(play){underruns.fetch_add(1,std::memory_order_relaxed);prefilled.store(false,std::memory_order_relaxed);}
 }
 rd.store(r+n,std::memory_order_release);
 btCallbacks.fetch_add(1);btFrames.fetch_add(count);return count;
}
class RadioPcmOutput:public AudioOutput{
 public:
 bool begin() override{return true;}
 bool stop() override{return true;}
 bool SetRate(int hz) override{Serial.printf("MP3 rate=%d\n",hz);return hz==44100;}
 bool ConsumeSample(int16_t sample[2]) override{
  uint32_t w=wr.load(std::memory_order_relaxed);
  if(w-rd.load(std::memory_order_acquire)>=ringSize)return false;
  pcmRing[w&(ringSize-1)].channel1=sample[0];
  pcmRing[w&(ringSize-1)].channel2=sample[1];
  wr.store(w+1,std::memory_order_release);return true;
 }
};
void connectionState(esp_a2d_connection_state_t state, void*) {
    Serial.printf("A2DP connection state: %d\n", (int)state);
}

// Return true to connect, false will continue scanning: You can can use this
// callback to build a list.
bool isValid(const char* ssid, esp_bd_addr_t address, int rssi){
   Serial.print("available SSID: ");
   Serial.println(ssid);
   return ssid && strcmp(ssid, "VAPPEBY Portable") == 0;
}

void setup() {
  Serial.begin(115200);
  delay(1500);
  Serial.println("BT test 0.14.1 - VAPPEBY - Emotion - volume 100 - 1MiB PCM");

  pcmRing=(Frame*)heap_caps_malloc(ringSize*sizeof(Frame),MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT);
  if(!pcmRing){Serial.println("PCM allocation failed");return;}
  a2dp_source.set_on_connection_state_changed(connectionState, nullptr);
  a2dp_source.set_on_audio_state_changed(audioStateChanged, nullptr);
  a2dp_source.set_ssid_callback(isValid);
  a2dp_source.set_auto_reconnect(false);
  a2dp_source.set_data_callback_in_frames(get_data_frames);
  a2dp_source.set_volume(100);
  a2dp_source.start();  

}

static std::atomic<uint32_t> retries{0}, netFill{0}, workerStack{0};
static void retryDelay(uint32_t &backoff){
 retries.fetch_add(1);
 netFill.store(0);
 workerStack.store(uxTaskGetStackHighWaterMark(nullptr));
 Serial.printf("[radio] retry in %u ms\n",(unsigned)backoff);
 vTaskDelay(pdMS_TO_TICKS(backoff));
 backoff=std::min<uint32_t>(10000,backoff*2);
}
void wifiTest(void*) {
  Preferences p;
  String ssid, password;
  if(p.begin("awc-radio",true)){
    ssid=p.getString("ssid","");
    password=p.getString("password","");
    p.end();
  }
  if(ssid.isEmpty()){Serial.println("WiFi: no saved radio credentials");vTaskDelete(nullptr);return;}
  void* net=heap_caps_malloc(NET_SIZE,MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT);
  void* codec=heap_caps_malloc(29192,MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT);
  if(!net||!codec){free(net);free(codec);Serial.println("Radio allocation failed");vTaskDelete(nullptr);return;}
  WiFi.mode(WIFI_STA);
  uint32_t backoff=500;
  String station;
  for(;;){
   if(WiFi.status()!=WL_CONNECTED){
    WiFi.begin(ssid.c_str(),password.c_str());
    uint32_t start=millis();
    while(WiFi.status()!=WL_CONNECTED && millis()-start<20000)vTaskDelay(pdMS_TO_TICKS(250));
    if(WiFi.status()!=WL_CONNECTED){Serial.println("[wifi] connection timeout");retryDelay(backoff);continue;}
    Serial.println("[wifi] connected");
   }
   if(station.isEmpty()){
    HTTPClient http;http.setTimeout(5000);
    if(http.begin("http://192.168.8.8:8088/api/stations")&&http.GET()==200){
     JsonDocument doc;
     if(!deserializeJson(doc,http.getString())){
      for(JsonObject item:doc.as<JsonArray>()){
       String name=item["name"].as<String>();String lower=name;lower.toLowerCase();
       if(lower.indexOf("emotion")>=0){station=name;break;}
      }
     }
    }
    http.end();
    if(station.isEmpty()){Serial.println("[radio] station lookup failed");retryDelay(backoff);continue;}
   }
   String encoded;const char* hex="0123456789ABCDEF";
   for(unsigned i=0;i<station.length();i++){unsigned char c=station[i];if(isalnum(c)||c=='-'||c=='_'||c=='.'||c=='~')encoded+=(char)c;else{encoded+='%';encoded+=hex[c>>4];encoded+=hex[c&15];}}
   Serial.printf("Radio station: %s\n",station.c_str());
   uint32_t req=flushRequest.fetch_add(1)+1;
   while(flushAck.load(std::memory_order_acquire)!=req)vTaskDelay(pdMS_TO_TICKS(20));
   {
    AudioFileSourceHTTPStream source;source.useHTTP10();
    String url="http://192.168.8.8:8088/api/stations/"+encoded+"/stream?codec=mp3&bitrate=128";
    if(source.open(url.c_str())){
     AudioFileSourceBuffer buffered(&source,net,NET_SIZE);
     uint8_t dummy=0;buffered.read(&dummy,0);
     uint32_t start=millis();
     while(buffered.getFillLevel()<131072&&millis()-start<10000&&WiFi.status()==WL_CONNECTED){buffered.loop();vTaskDelay(1);}
     RadioPcmOutput output;AudioGeneratorMP3 decoder(codec,29192);
     if(decoder.begin(&buffered,&output)){
      uint32_t lastProgress=millis(),lastWrite=wr.load(),started=millis(),lastStats=0;
      while(decoder.isRunning()&&WiFi.status()==WL_CONNECTED){
       workerTick.store(millis());
       uint32_t t=micros();
       bool ok=decoder.loop();
       uint32_t elapsed=micros()-t,old=loopMaxUs.load();
       while(elapsed>old&&!loopMaxUs.compare_exchange_weak(old,elapsed)){}
       workerTick.store(millis());
       if(!ok){Serial.println("[radio] decoder loop ended");break;}
       uint32_t now=millis(),w=wr.load();
       if(w!=lastWrite || w-rd.load(std::memory_order_acquire)>=ringSize-128){lastProgress=now;lastWrite=w;}
       if(now-lastProgress>4000){Serial.println("[radio] decoder stalled");break;}
       if(now-started>10000)backoff=500;
       if(now-lastStats>=1000){lastStats=now;netFill.store(buffered.getFillLevel());workerStack.store(uxTaskGetStackHighWaterMark(nullptr));}
       vTaskDelay(1);
      }
      decoder.stop();
     }
     buffered.close();
    }else Serial.println("[radio] stream open failed");
   }
   retryDelay(backoff);
  }
}
void loop() {
  static bool wifiStarted=false;
  if(pcmRing && !wifiStarted && btAudioState.load()==2){
    wifiStarted=true;
    if(xTaskCreatePinnedToCore(wifiTest,"wifi-test",8192,nullptr,1,nullptr,1)!=pdPASS){wifiStarted=false;Serial.println("WiFi task creation failed");delay(1000);}
  }
  // to prevent watchdog in release > 1.0.6
  static uint32_t last=0;
  if(millis()-last>=1000){last=millis();Serial.printf("PCM fill=%u silence/s=%u underruns/s=%u internal=%u\n",(unsigned)(wr.load()-rd.load()),(unsigned)silentFrames.exchange(0),(unsigned)underruns.exchange(0),(unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT));Serial.printf("Audio state=%d callbacks/s=%lu frames/s=%lu\n",btAudioState.load(),(unsigned long)btCallbacks.exchange(0),(unsigned long)btFrames.exchange(0));}
  static uint32_t diag=0;
  if(millis()-diag>=1000){diag=millis();Serial.printf("Net fill=%u retries=%u worker stack=%u RSSI=%d\n",(unsigned)netFill.load(),(unsigned)retries.load(),(unsigned)workerStack.load(),WiFi.status()==WL_CONNECTED?WiFi.RSSI():0);}
  static uint32_t timing=0;
  if(millis()-timing>=1000){timing=millis();uint32_t tick=workerTick.load();Serial.printf("Decoder loop max us=%u last progress age ms=%u\n",(unsigned)loopMaxUs.exchange(0),tick?(unsigned)(millis()-tick):0);}
  delay(10);
}