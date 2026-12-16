#pragma once
// Included once by main.cpp. IDF 4.4.7 has no scheduler run-time counters
// in this SDK. Sample the scheduled TCB on each core at the OS tick instead.
#include <esp_freertos_hooks.h>
#include "RadioActivity.h"
#include "ReceiveHealth.h"

namespace radioHealth {
std::atomic<unsigned> recent{0};
std::atomic<bool> negotiating{false};
enum Slot : unsigned { Idle, Http, WifiTask, Tcp, Pump, Screen, Loop, Controller, Btu, Btc, BtApp, Hci, Feed, Mixer, Other, Count };
// Only ordinary internal DRAM is touched from the tick hook. Single writer
// per row. Handles are comparison tokens only and never dereferenced.
struct Core {
  TaskHandle_t task[Other];
  uint32_t samples[Count];
};
static Core cores[2];
static void IRAM_ATTR tick(){
  auto& row=cores[xPortGetCoreID()];
  const TaskHandle_t running=xTaskGetCurrentTaskHandle();
  unsigned i=0;
  while(i<Other && __atomic_load_n(&row.task[i],__ATOMIC_RELAXED)!=running)++i;
  const unsigned value=__atomic_load_n(&row.samples[i],__ATOMIC_RELAXED);
  __atomic_store_n(&row.samples[i],value+1,__ATOMIC_RELAXED);
}
static unsigned sample(unsigned core,unsigned index){
  return __atomic_load_n(&cores[core].samples[index],__ATOMIC_RELAXED);
}
uint32_t displayTicks(){return sample(0,Screen);}

struct Telemetry {
  uint32_t previous[2][Count]{},latest[Count]{};
  unsigned hooks=0,printed=UINT32_MAX,seen=0;
  unsigned freeAtLow=0,blockAtLow=0,psAtLow=0,changes=0;
  HeapWindow heap;
  unsigned freeMin=UINT32_MAX,blockMin=UINT32_MAX,freeMask=0;
  bool speaker=false,bt=false;
  void assign(unsigned i,TaskHandle_t handle){
    for(auto& row:cores)__atomic_store_n(&row.task[i],handle,__ATOMIC_RELAXED);
  }
  void tasks(bool started,bool internal){
    if(started!=bt){
      bt=started;
      assign(Controller,xTaskGetHandle("btController"));
      assign(Btu,xTaskGetHandle("BTU_TASK"));
      assign(Btc,xTaskGetHandle("BTC_TASK"));
      assign(BtApp,xTaskGetHandle("BtAppT"));
      assign(Hci,xTaskGetHandle("hciT"));
    }
    if(speaker!=internal){
      speaker=internal;
      assign(Feed,internal?xTaskGetHandle("awc-speaker"):nullptr);
      assign(Mixer,internal?xTaskGetHandle("spk_task"):nullptr);
    }
  }
  void begin(TaskHandle_t display){
    assign(Http,xTaskGetHandle("awc-http"));
    assign(WifiTask,xTaskGetHandle("wifi"));
    assign(Tcp,xTaskGetHandle("tiT"));
    assign(Pump,xTaskGetHandle("wg-pump"));
    assign(Screen,display);
    assign(Loop,xTaskGetCurrentTaskHandle());
    for(unsigned c=0;c<2;++c){
      cores[c].task[Idle]=xTaskGetIdleTaskHandleForCPU(c);
      if(esp_register_freertos_tick_hook_for_cpu(tick,c)==ESP_OK)hooks|=1u<<c;
    }
  }
  void watch(unsigned now,unsigned active){
    if(now-heap.last<250)return;
    const auto low=heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT);
    if(low<heap.minimum){
      constexpr unsigned caps=MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT;
      freeAtLow=heap_caps_get_free_size(caps);
      blockAtLow=heap_caps_get_largest_free_block(caps);
      psAtLow=heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
      ++changes;
    }
    active|=recent.exchange(0);
    // Sample task context only. A new lifetime low is not required to
    // see a later dip near the 20 KiB target.
    constexpr unsigned caps=MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT;
    const unsigned available=heap_caps_get_free_size(caps); // four samples/s
    if(available<freeMin){freeMin=available;freeMask=active;}
    if(active || available<20480){
      const unsigned largest=heap_caps_get_largest_free_block(caps);
      if(largest<blockMin)blockMin=largest;
    }
    seen|=active;
    heap.sample(now,low,active);
  }
  void log(PeriodicReport& out){
    if(printed!=heap.minimum){
      printed=heap.minimum;
      out.printf("[LOW] observed_ms=%u min=%u activity_mask=%u free=%u largest=%u ps=%u lows=%u loop_stack=%u\n",
        unsigned(heap.observed),printed,unsigned(heap.flags),freeAtLow,blockAtLow,psAtLow,changes,unsigned(uxTaskGetStackHighWaterMark(nullptr)));
    }
    out.printf("[ACT] mask=%u cpu_hooks=%u\n",seen,hooks);
    if(freeMin!=UINT32_MAX)out.printf("[RAM WINDOW] sampled_min=%u mask=%u busy_block_min=%d\n",
      freeMin,freeMask,blockMin==UINT32_MAX?-1:int(blockMin));
    freeMin=blockMin=UINT32_MAX;
    seen=0;
    for(unsigned c=0;c<2;++c){
      if(!(hooks&(1u<<c)))continue;
      unsigned total=0;
      for(unsigned i=0;i<Count;++i){
        uint32_t value=sample(c,i);
        latest[i]=value-previous[c][i];previous[c][i]=value;
        total+=latest[i];
      }
      if(!total)continue;
      const auto pct=[&](unsigned i){return unsigned((100ULL*latest[i]+total/2)/total);};
      out.printf("[CPU%u] n=%u busy_pct=%u http=%u wifi=%u tcp=%u wg=%u ui=%u loop=%u bt=%u/%u/%u spk=%u/%u other=%u app_hci=%u/%u\n",
        c,total,100u-pct(Idle),pct(Http),pct(WifiTask),pct(Tcp),pct(Pump),pct(Screen),pct(Loop),
        pct(Controller),pct(Btu),pct(Btc),pct(Feed),pct(Mixer),pct(Other),pct(BtApp),pct(Hci));
    }
  }
};
}
