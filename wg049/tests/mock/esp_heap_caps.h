#pragma once
#include <cstdlib>
constexpr unsigned MALLOC_CAP_SPIRAM=1,MALLOC_CAP_INTERNAL=2,MALLOC_CAP_8BIT=4;
static unsigned freePs=4u<<20,heap=30000,allocations=0;
static unsigned heap_caps_get_free_size(unsigned caps){return caps&1?freePs:heap;}
static unsigned heap_caps_get_largest_free_block(unsigned c){return heap_caps_get_free_size(c);}
static unsigned heap_caps_get_total_size(unsigned){return 4u<<20;}
static void* heap_caps_malloc(unsigned n,unsigned caps){
  assert((caps&1) && n<=freePs);
  ++allocations;freePs-=n;
  return std::malloc(n);
}
static void heap_caps_free(void* p){std::free(p);}
