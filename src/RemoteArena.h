#pragma once
#include "RemotePolicy.h"
#include "RemoteProfile.h"
#include "WifiProfiles.h"
#include <atomic>
#ifndef AWC_ARENA_TEST
#include <esp_heap_caps.h>
#include <esp_timer.h>
#include <soc/soc_memory_layout.h>
#include <multi_heap.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <mbedtls/platform.h>

#if !defined(CONFIG_IDF_TARGET_ESP32) || !defined(MBEDTLS_PLATFORM_MEMORY) || \
    defined(MBEDTLS_PLATFORM_CALLOC_MACRO) || defined(MBEDTLS_PLATFORM_FREE_MACRO)
#error Review TLS allocation and hardware buffers for this SDK
#endif
#endif

namespace remote {
// Single private heap for one short-lived task. No runtime changes to global
// mbedTLS callbacks. No DMA clients, object transfer or asynchronous frees.
// Exactly one translation unit owns these GNU ld wrappers (RemoteTls.cpp).
struct Arena {
  std::atomic<uintptr_t> owner{0},base{0};
  std::atomic<bool> wrongContext{false};
  multi_heap_handle_t heap=nullptr;
  void* region=nullptr;
  size_t baseline=0;
  unsigned allocations=0,frees=0,large=0,failed=0;
  Profile* profile=nullptr;
  bool current() const {
    const auto task=owner.load(std::memory_order_acquire);
    if(!task || xPortInIsrContext()) return false;
    return isolated(task,reinterpret_cast<uintptr_t>(xTaskGetCurrentTaskHandle()),false);
  }
  bool owns(const void* ptr) const {
    const uintptr_t first=base.load(std::memory_order_acquire);
    return first && uintptr_t(ptr)-first<arenaBytes;
  }
  bool begin(Profile* counters=nullptr) {
    region=heap_caps_malloc(arenaBytes,MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT);
    if(!region) return false;
    if(!esp_ptr_external_ram(region) ||
       !esp_ptr_external_ram(static_cast<uint8_t*>(region)+arenaBytes-1)) {
      heap_caps_free(region);region=nullptr;return false;
    }
    heap=multi_heap_register(region,arenaBytes);
    if(!heap) {heap_caps_free(region);region=nullptr;return false;}
    baseline=multi_heap_free_size(heap);
    allocations=frees=large=failed=0;
    profile=counters;
    wrongContext=false;
    base.store(uintptr_t(region),std::memory_order_release);
    owner.store(reinterpret_cast<uintptr_t>(xTaskGetCurrentTaskHandle()),std::memory_order_release);
    return true;
  }
  void* allocate(size_t n,size_t size) {
    const size_t bytes=checkedBytes(n,size);
    const bool sample=profile && (bytes>=16384 || (allocations&63u)==0);
    const uint32_t start=sample?uint32_t(esp_timer_get_time()):0;
    void* p=bytes?multi_heap_malloc(heap,bytes):nullptr;
    if(!p) {++failed;return nullptr;}
    ++allocations;
    if(bytes>=16384) ++large;
    memset(p,0,bytes);
    if(profile) profile->allocation(bytes,sample,sample?uint32_t(esp_timer_get_time())-start:0);
    return p;
  }
  void release(void* p) {
    const bool sample=profile && (frees&63u)==0;
    ++frees;
    const uint32_t start=sample?uint32_t(esp_timer_get_time()):0;
    multi_heap_free(heap,p);
    if(sample) {
      profile->freeUs+=uint32_t(esp_timer_get_time())-start;
      ++profile->sampleF;
    }
  }
  bool end(size_t& peak) {
    profile=nullptr;
    owner.store(0,std::memory_order_release);
    peak=baseline-multi_heap_minimum_free_size(heap);
    bool clean=allocations==frees && multi_heap_free_size(heap)==baseline &&
               multi_heap_check(heap,false);
    // Even an aborted handshake cannot strand allocations across attempts.
    radioWifi::wipe(region,arenaBytes);
    // All session objects have been destroyed. Keep the range protected
    // through the wipe, then retire it before the address can be reused.
    base.store(0,std::memory_order_release);
    heap_caps_free(region);
    region=nullptr;heap=nullptr;
    return clean && !wrongContext.load();
  }
};
static Arena tlsHeap;
}

extern "C" void* __real_mbedtls_calloc(size_t,size_t);
extern "C" void __real_mbedtls_free(void*);
extern "C" void* __wrap_mbedtls_calloc(size_t n,size_t size) {
  auto& a=remote::tlsHeap;
  if(a.current()) return a.allocate(n,size);
  return __real_mbedtls_calloc(n,size);
}
extern "C" void __wrap_mbedtls_free(void* p) {
  if(!p) return;
  auto& a=remote::tlsHeap;
  // Classify the address first, even in an ISR or on the other core.
  // Never delegate a private pointer to the system heap. Only the owner
  // can touch the lock-free private heap. A rejected free fails the test.
  if(!a.owns(p)) {__real_mbedtls_free(p);return;}
  if(!a.current()) {a.wrongContext.store(true);return;}
  a.release(p);
}
