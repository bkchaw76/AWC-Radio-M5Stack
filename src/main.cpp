#include <Arduino.h>
#include <atomic>
#include <WiFi.h>
#include <HTTPClient.h>
#include <Preferences.h>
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
static int16_t btToneSamples[100];
static std::atomic<uint32_t> btCallbacks{0}, btFrames{0};
static std::atomic<int> btAudioState{-1};
void audioStateChanged(esp_a2d_audio_state_t state, void*) { btAudioState.store((int)state); }
int32_t get_data_frames(Frame *frame, int32_t frame_count) {
    static unsigned pos=0;
    for(int32_t i=0;i<frame_count;i++){
        frame[i].channel1=btToneSamples[pos];
        frame[i].channel2=btToneSamples[pos];
        if(++pos==100)pos=0;
    }
    btCallbacks.fetch_add(1, std::memory_order_relaxed);
    btFrames.fetch_add(frame_count, std::memory_order_relaxed);
    return frame_count;
}
void connectionState(esp_a2d_connection_state_t state, void*) {
    Serial.printf("A2DP connection state: %d\n", (int)state);
}

// Return true to connect, false will continue scanning: You can can use this
// callback to build a list.
bool isValid(const char* ssid, esp_bd_addr_t address, int rssi){
   Serial.print("available SSID: ");
   Serial.println(ssid);
   return ssid && strcmp(ssid, "Mi True Wireless Earphones") == 0;
}

void setup() {
  Serial.begin(115200);
  delay(1500);
  Serial.println("BT test 0.10 - WiFi coexistence");

  for(unsigned i=0;i<100;i++) btToneSamples[i]=(int16_t)(12000.0*sin(2.0*PI*i/100.0));
  a2dp_source.set_on_connection_state_changed(connectionState, nullptr);
  a2dp_source.set_on_audio_state_changed(audioStateChanged, nullptr);
  a2dp_source.set_ssid_callback(isValid);
  a2dp_source.set_auto_reconnect(false);
  a2dp_source.set_data_callback_in_frames(get_data_frames);
  a2dp_source.set_volume(45);
  a2dp_source.start();  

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
  WiFi.mode(WIFI_STA);
  WiFi.begin(ssid.c_str(),password.c_str());
  for(;;){
    if(WiFi.status()==WL_CONNECTED){
      HTTPClient http;
      http.setConnectTimeout(3000);
      http.setTimeout(3000);
      if(http.begin("http://192.168.8.8:8088/api/stations")){
        int code=http.GET();
        size_t bytes=0;
        if(code==200){String body=http.getString();bytes=body.length();}
        Serial.printf("WiFi HTTP: %d bytes=%u RSSI=%d\n",code,(unsigned)bytes,WiFi.RSSI());
        http.end();
      }
    }else Serial.printf("WiFi status=%d\n",(int)WiFi.status());
    vTaskDelay(pdMS_TO_TICKS(5000));
  }
}
void loop() {
  static bool wifiStarted=false;
  if(!wifiStarted && btAudioState.load()==2){
    wifiStarted=true;
    if(xTaskCreatePinnedToCore(wifiTest,"wifi-test",8192,nullptr,1,nullptr,1)!=pdPASS)Serial.println("WiFi task creation failed");
  }
  // to prevent watchdog in release > 1.0.6
  static uint32_t last=0;
  if(millis()-last>=1000){last=millis();Serial.printf("Audio state=%d callbacks/s=%lu frames/s=%lu\n",btAudioState.load(),(unsigned long)btCallbacks.exchange(0),(unsigned long)btFrames.exchange(0));}
  delay(10);
}