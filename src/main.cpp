#include <Arduino.h>
#include <atomic>
#include <algorithm>
#include <cstring>
#include <WiFi.h>
#include <HTTPClient.h>
#include <Preferences.h>
#include <ArduinoJson.h>
#include <AudioFileSource.h>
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
static std::atomic<uint32_t> loopMaxUs{0},workerTick{0};
static constexpr uint32_t NET_SIZE=262144;
static std::atomic<uint32_t> wr{0},rd{0},btCallbacks{0},btFrames{0},underruns{0},silentFrames{0};
static std::atomic<int> btAudioState{-1};
static std::atomic<bool> prefilled{false};
void audioStateChanged(esp_a2d_audio_state_t state,void*){btAudioState.store((int)state);}
int32_t get_data_frames(Frame* frame,int32_t count){
 if(count<=0 || !frame)return 0;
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
  Serial.println("BT test 0.15.2 - VAPPEBY - 128kbps - Emotion - volume 100 - 1MiB PCM");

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

static uint8_t* compressed=nullptr;
static void* codec=nullptr;
static std::atomic<uint32_t> nw{0},nr{0},rxBytes{0},netStack{0};
static std::atomic<bool> session{false},ended{false},drained{true};
static uint32_t availableMP3(){return nw.load(std::memory_order_acquire)-nr.load(std::memory_order_acquire);}
class RingSource: public AudioFileSource {
 uint32_t pos=0;
 bool opened=true;
 public:
 uint32_t read(void* data,uint32_t len) override {
  if(!len)return 0;
  uint32_t total=0;
  while(total<len && opened){
   uint32_t r=nr.load(std::memory_order_relaxed);
   uint32_t n=std::min<uint32_t>(len-total,nw.load(std::memory_order_acquire)-r);
   if(n){
    uint32_t offset=r&(NET_SIZE-1), first=std::min<uint32_t>(n,NET_SIZE-offset);
    memcpy((uint8_t*)data+total,compressed+offset,first);
    if(n>first)memcpy((uint8_t*)data+total+first,compressed,n-first);
    nr.store(r+n,std::memory_order_release);total+=n;pos+=n;
   }else if(ended.load(std::memory_order_acquire))break;
   else vTaskDelay(1);
  }
  return total;
 }
 bool isOpen() override{return opened;}
 bool close() override{opened=false;return true;}
 uint32_t getSize() override{return 0;}
 uint32_t getPos() override{return pos;}
};
static void decodeTask(void*){
 for(;;){
  if(!session.load(std::memory_order_acquire)){vTaskDelay(1);continue;}
  while(availableMP3()<65536 && !ended.load())vTaskDelay(1);
  RingSource source;
  RadioPcmOutput output;
  AudioGeneratorMP3 decoder(codec,29192);
  if(availableMP3() && decoder.begin(&source,&output)){
   while(decoder.isRunning()){
    workerTick.store(millis());
    uint32_t t=micros();
    bool ok=decoder.loop();
    uint32_t elapsed=micros()-t,old=loopMaxUs.load();
    while(elapsed>old&&!loopMaxUs.compare_exchange_weak(old,elapsed)){}
    workerTick.store(millis());
    workerStack.store(uxTaskGetStackHighWaterMark(nullptr));
    if(!ok)break;
    vTaskDelay(1);
   }
   decoder.stop();
  }
  // Signal network owner to close this session even on decoder failure.
  drained.store(true,std::memory_order_release);
  while(session.load(std::memory_order_acquire))vTaskDelay(1);
 }
}
static void retryDelay(uint32_t &backoff){
 retries.fetch_add(1);
 Serial.printf("[radio] retry in %u ms\n",(unsigned)backoff);
 vTaskDelay(pdMS_TO_TICKS(backoff));
 backoff=std::min<uint32_t>(5000,backoff*2);
}
void wifiTest(void*) {
 Preferences p;
 String ssid,password;
 if(p.begin("awc-radio",true)){ssid=p.getString("ssid","");password=p.getString("password","");p.end();}
 if(ssid.isEmpty()){Serial.println("WiFi: no saved credentials");vTaskDelete(nullptr);return;}
 compressed=(uint8_t*)heap_caps_malloc(NET_SIZE,MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT);
 codec=heap_caps_malloc(29192,MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT);
 if(!compressed||!codec){free(compressed);free(codec);Serial.println("Allocation failed");vTaskDelete(nullptr);return;}
 if(xTaskCreatePinnedToCore(decodeTask,"mp3-decode",6144,nullptr,2,nullptr,1)!=pdPASS){
  free(compressed);free(codec);Serial.println("Decoder task creation failed");vTaskDelete(nullptr);return;
 }
 WiFi.mode(WIFI_STA);
 uint32_t backoff=500;
 for(;;){
  if(WiFi.status()!=WL_CONNECTED){
   WiFi.begin(ssid.c_str(),password.c_str());
   uint32_t start=millis();
   while(WiFi.status()!=WL_CONNECTED && millis()-start<20000)vTaskDelay(pdMS_TO_TICKS(250));
   if(WiFi.status()!=WL_CONNECTED){retryDelay(backoff);continue;}
   Serial.println("[wifi] connected");
  }
  WiFiClient client;
  HTTPClient http;
  http.useHTTP10(true);
  http.setConnectTimeout(4000);
  http.setTimeout(5000);
  const char* url="http://192.168.8.8:8088/api/stations/Emotion%2098.3/stream?codec=mp3&bitrate=128";
  int status=http.begin(client,url)?http.GET():-1;
  Serial.printf("[http] status=%d\n",status);
  if(status==200){
   nw.store(0);nr.store(0);ended.store(false);drained.store(false);
   session.store(true,std::memory_order_release);
   auto* stream=http.getStreamPtr();
   uint32_t lastRx=millis(),started=lastRx;
   int remaining=http.getSize();
   while(stream && !drained.load() && WiFi.status()==WL_CONNECTED){
    netStack.store(uxTaskGetStackHighWaterMark(nullptr));
    uint32_t w=nw.load(std::memory_order_relaxed),freeBytes=NET_SIZE-(w-nr.load(std::memory_order_acquire));
    if(!freeBytes){lastRx=millis();vTaskDelay(1);continue;}
    int ready=stream->available();
    if(ready>0){
     uint32_t offset=w&(NET_SIZE-1);
     uint32_t n=std::min<uint32_t>(4096,std::min<uint32_t>(ready,std::min<uint32_t>(freeBytes,NET_SIZE-offset)));
     if(remaining>=0)n=std::min<uint32_t>(n,remaining);
     if(!n)break;
     int got=stream->read(compressed+offset,n);
     if(got>0){
      nw.store(w+got,std::memory_order_release);rxBytes.fetch_add(got);
      lastRx=millis();if(remaining>=0)remaining-=got;
      if(millis()-started>10000)backoff=500;
     }
    }else if(!stream->connected() || remaining==0){Serial.println("[http] EOF");break;}
    if(millis()-lastRx>12000){Serial.println("[http] no data for 12s");break;}
    vTaskDelay(1);
   }
   ended.store(true,std::memory_order_release);
   http.end();
   while(!drained.load(std::memory_order_acquire))vTaskDelay(1);
   session.store(false,std::memory_order_release);
   // Give decoder time to observe the session boundary before next open.
   vTaskDelay(pdMS_TO_TICKS(50));
   }else {
   if(status>0){
    auto* errorStream=http.getStreamPtr();
    char body[513]; size_t used=0;
    uint32_t start=millis();
    while(errorStream && used<512 && millis()-start<1000){
     if(errorStream->available()>0){
      int c=errorStream->read();
      if(c>=0)body[used++]=(char)c;
     }else if(!errorStream->connected() || (http.getSize()>=0 && used>=(size_t)http.getSize()))break;
     else vTaskDelay(1);
    }
    body[used]=0;
    Serial.printf("[http] error body: %s\n",body);
   }
   http.end();
  }
  retryDelay(backoff);
 }
}
void loop() {
  static bool wifiStarted=false;
  if(pcmRing && !wifiStarted && btAudioState.load()==2){
    wifiStarted=true;
    if(xTaskCreatePinnedToCore(wifiTest,"wifi-test",6144,nullptr,1,nullptr,1)!=pdPASS){wifiStarted=false;Serial.println("WiFi task creation failed");delay(1000);}
  }
  // to prevent watchdog in release > 1.0.6
  static uint32_t last=0;
  if(millis()-last>=1000){last=millis();Serial.printf("PCM fill=%u silence/s=%u underruns/s=%u internal=%u\n",(unsigned)(wr.load()-rd.load()),(unsigned)silentFrames.exchange(0),(unsigned)underruns.exchange(0),(unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT));Serial.printf("Audio state=%d callbacks/s=%lu frames/s=%lu\n",btAudioState.load(),(unsigned long)btCallbacks.exchange(0),(unsigned long)btFrames.exchange(0));}
  static uint32_t diag=0;
  if(millis()-diag>=1000){diag=millis();Serial.printf("Net fill=%u retries=%u worker stack=%u RSSI=%d\n",(unsigned)availableMP3(),(unsigned)retries.load(),(unsigned)workerStack.load(),WiFi.status()==WL_CONNECTED?WiFi.RSSI():0);}
  static uint32_t rxLast=0,rxHistory[10]={},rxIndex=0,rxCount=0;
  if(millis()-rxLast>=1000){uint32_t now=millis(),rate=(uint64_t)rxBytes.exchange(0)*1000/(now-rxLast);rxLast=now;rxHistory[rxIndex++%10]=rate;rxCount=std::min<uint32_t>(10,rxCount+1);uint32_t sum=0;for(uint32_t i=0;i<rxCount;i++)sum+=rxHistory[i];Serial.printf("HTTP bytes/s=%u avg10=%u net stack=%u session=%d ended=%d\n",(unsigned)rate,(unsigned)(sum/rxCount),(unsigned)netStack.load(),(int)session.load(),(int)ended.load());}
  static uint32_t timing=0;
  if(millis()-timing>=1000){timing=millis();uint32_t tick=workerTick.load();Serial.printf("Decoder loop max us=%u loop entry/exit age ms=%u\n",(unsigned)loopMaxUs.exchange(0),tick?(unsigned)(millis()-tick):0);}
  delay(10);
}