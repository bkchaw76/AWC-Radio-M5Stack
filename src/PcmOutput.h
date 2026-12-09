#pragma once
#include <Arduino.h>
#include <atomic>
#include <esp_heap_caps.h>
#include <soc/soc_memory_layout.h>
#include "BluetoothA2DPSource.h"

class PcmOutput : public Print {
 public:
 static constexpr uint32_t capacity=262144, prefill=196608;
 struct Stats { uint32_t calls=0, underruns=0, missing=0, min_fill=UINT32_MAX, max_gap=0,last_call=0,max_read=0,short_writes=0,dropped=0,prefill_calls=0; };
 private:
 uint8_t* data=nullptr;
 std::atomic<uint32_t> head{0},tail{0},flushAt{0},generation{0};
 uint32_t seen=0;
 bool prefilling=true;
 portMUX_TYPE mux=portMUX_INITIALIZER_UNLOCKED;
 Stats stats;
 BluetoothA2DPSource bt;
 static PcmOutput* instance;
 static int32_t callback(uint8_t* out,int32_t len){return instance->consume(out,len);}
 int32_t consume(uint8_t* out,int32_t len){
   if(!out || len<=0)return 0;
   uint32_t start=millis(), g=generation.load(std::memory_order_acquire);
   if(g!=seen){tail.store(flushAt.load(std::memory_order_relaxed),std::memory_order_release);seen=g;prefilling=true;}
   uint32_t t=tail.load(std::memory_order_relaxed), n=head.load(std::memory_order_acquire)-t;
   if(prefilling && n>=prefill)prefilling=false;
   bool waiting=prefilling;
   uint32_t take=waiting?0:((n<(uint32_t)len?n:(uint32_t)len)&~3u);
   if(take){
     uint32_t pos=t&(capacity-1), first=take<capacity-pos?take:capacity-pos;
     memcpy(out,data+pos,first);memcpy(out+first,data,take-first);
     tail.store(t+take,std::memory_order_release);
   }
   memset(out+take,0,len-take);
   uint32_t elapsed=millis()-start;
   portENTER_CRITICAL(&mux);
   if(waiting)++stats.prefill_calls;
   else {
     ++stats.calls;
     if(n<stats.min_fill)stats.min_fill=n;
     if(take<(uint32_t)len){++stats.underruns;stats.missing+=len-take;}
     if(stats.last_call && start-stats.last_call>stats.max_gap)stats.max_gap=start-stats.last_call;
     if(elapsed>stats.max_read)stats.max_read=elapsed;
   }
   stats.last_call=waiting?0:start;
   portEXIT_CRITICAL(&mux);
   return len;
 }
 public:
 bool allocate(){
   data=(uint8_t*)heap_caps_malloc(capacity,MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT);
   if(!data || !esp_ptr_external_ram(data)){if(data)heap_caps_free(data);data=nullptr;return false;}
   instance=this;return true;
 }
 BluetoothA2DPSource& source(){return bt;}
 bool isConnected(){return bt.is_connected();}
 void setVolume(float v){bt.set_volume((int)(v*127));}
 void clear(){flushAt.store(head.load(std::memory_order_relaxed),std::memory_order_relaxed);generation.fetch_add(1,std::memory_order_release);}
 uint32_t fill(){return head.load(std::memory_order_relaxed)-tail.load(std::memory_order_acquire);}
 void start(bool wait){
   bt.start_raw("VAPPEBY Portable",callback);
   if(wait)while(!bt.is_connected())delay(200);
 }
 size_t write(uint8_t b) override {return write(&b,1);}
 size_t write(const uint8_t* in,size_t len) override {
   if(!data || !in || !len)return 0;
   uint32_t start=millis(), h=head.load(std::memory_order_relaxed);
   while(len>capacity-(h-tail.load(std::memory_order_acquire))){
     if(!isConnected() || millis()-start>=1000){
       portENTER_CRITICAL(&mux);++stats.short_writes;stats.dropped+=len;portEXIT_CRITICAL(&mux);return 0;
     }
     delay(5);
   }
   uint32_t pos=h&(capacity-1),first=len<capacity-pos?len:capacity-pos;
   memcpy(data+pos,in,first);memcpy(data,in+first,len-first);
   head.store(h+len,std::memory_order_release);
   return len;
 }
 Stats snapshot(){
   portENTER_CRITICAL(&mux);Stats result=stats;uint32_t last=stats.last_call;stats=Stats{};stats.last_call=last;portEXIT_CRITICAL(&mux);return result;
 }
};
PcmOutput* PcmOutput::instance=nullptr;
