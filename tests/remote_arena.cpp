// Exercise actual linker entry points and owner checks. Only the SDK heap,
// ISR and task identity functions are substituted.
#define AWC_ARENA_TEST
#include <cassert>
#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <atomic>
#include <thread>
#include <cstdint>
static thread_local unsigned identity;
static thread_local bool irq;
static bool exhausted;
static size_t used,peak;
static std::atomic<unsigned> ordinary{0},released{0};
using multi_heap_handle_t=void*;
enum { MALLOC_CAP_SPIRAM=1,MALLOC_CAP_8BIT=2 };
static bool xPortInIsrContext(){return irq;}
static void* xTaskGetCurrentTaskHandle(){return &identity;}
static bool esp_ptr_external_ram(void*){return true;}
static void* heap_caps_malloc(size_t n,unsigned flags){assert(flags==3);return malloc(n);}
static void heap_caps_free(void* p){free(p);}
static void* multi_heap_register(void* region,size_t){used=peak=0;return region;}
static size_t multi_heap_free_size(void*){return 100000-used;}
static size_t multi_heap_minimum_free_size(void*){return 100000-peak;}
static bool multi_heap_check(void*,bool){return !used;}
static void* multi_heap_malloc(void* region,size_t n) {
  assert(!used);
  if(exhausted) return nullptr;
  used=n;if(n>peak) peak=n;
  return memset(region,0xab,n);
}
static void multi_heap_free(void* region,void* p){assert(used && p==region);used=0;}
static uint32_t esp_timer_get_time(){static uint32_t clock=0;return ++clock;}
#include "RemoteArena.h"
extern "C" void* __real_mbedtls_calloc(size_t n,size_t size){++ordinary;return calloc(n,size);}
extern "C" void __real_mbedtls_free(void* p){++released;free(p);}

int main() {
  auto& arena=remote::tlsHeap;
  void* outside=__wrap_mbedtls_calloc(1,5);
  remote::Profile profile{};
  assert(arena.begin(&profile));
  __wrap_mbedtls_free(outside);
  auto independent=[](){
    void* other=__wrap_mbedtls_calloc(1,64);
    assert(other && !remote::tlsHeap.owns(other));
    __wrap_mbedtls_free(other);
  };
  irq=true;independent();irq=false;
  std::thread concurrent([&](){for(int i=0;i<1000;++i) independent();});
  for(int i=0;i<32;++i) {
    auto* p=static_cast<uint8_t*>(__wrap_mbedtls_calloc(2,8192));
    assert(arena.owns(p) && !p[0] && !p[16383]);
    __wrap_mbedtls_free(p);
  }
  concurrent.join();
  assert(ordinary==1002 && ordinary==released);
  exhausted=true;
  assert(!__wrap_mbedtls_calloc(1,20000) && !__wrap_mbedtls_calloc(SIZE_MAX,2));
  assert(ordinary==1002 && arena.failed==2 && arena.large==32 && arena.frees==32);
  size_t high=0;
  assert(arena.end(high) && high==16384);
  assert(profile.largeUs==32 && profile.sizes[3]==32 && profile.requested==32*16384);
  assert(!profile.sampleA && profile.sampleF==1 && profile.freeUs==1 && !arena.profile);
  assert(!arena.current());
  exhausted=false;
  assert(arena.begin());
  void* privateBlock=__wrap_mbedtls_calloc(1,24);
  unsigned defaults=released.load();
  std::thread foreign([&](){__wrap_mbedtls_free(privateBlock);});
  foreign.join();
  assert(arena.wrongContext && !arena.frees && released==defaults);
  irq=true;__wrap_mbedtls_free(privateBlock);irq=false;
  assert(!arena.frees && released==defaults);
  __wrap_mbedtls_free(privateBlock);
  assert(arena.frees==1 && !arena.end(high));
  assert(!arena.owns(privateBlock));
  assert(arena.begin() && !arena.wrongContext && __wrap_mbedtls_calloc(1,10));
  assert(!arena.end(high)); // unmatched release is detected, region still reclaimed
  assert(!arena.region && !arena.current());
  puts("PASS isolated TLS allocation, simultaneous callers, overflow and failure cleanup");
}
