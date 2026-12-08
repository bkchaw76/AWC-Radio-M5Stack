#include <Arduino.h>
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
static int16_t btToneSamples[337];
int32_t get_data_frames(Frame *frame, int32_t frame_count) {
    static unsigned pos=0;
    for(int32_t i=0;i<frame_count;i++){
        frame[i].channel1=btToneSamples[pos];
        frame[i].channel2=btToneSamples[pos];
        if(++pos==337)pos=0;
    }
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
  Serial.println("BT test 0.8 - precomputed tone");

  for(unsigned i=0;i<337;i++) btToneSamples[i]=(int16_t)(3000.0*sin(2.0*PI*i/337.0));
  a2dp_source.set_on_connection_state_changed(connectionState, nullptr);
  a2dp_source.set_ssid_callback(isValid);
  a2dp_source.set_auto_reconnect(false);
  a2dp_source.set_data_callback_in_frames(get_data_frames);
  a2dp_source.set_volume(15);
  a2dp_source.start();  

}

void loop() {
  // to prevent watchdog in release > 1.0.6
  delay(10);
}