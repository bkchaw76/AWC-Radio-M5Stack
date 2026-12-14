#include "HttpScratch.h"
#include <cassert>
#include <cstdio>

int main() {
  HttpScratch* slot=nullptr;
  alignas(HttpScratch) uint8_t storage[1024];
  unsigned allocations=0,releases=0;
  bool available=false,first=false,last=false;
  auto allocate=[&](size_t n)->void* {
    assert(n==sizeof(storage));
    ++allocations;
    return available?storage:nullptr;
  };
  auto check=[&](uint8_t* p){return (p==storage && first) || (p==storage+1023 && last);};
  auto drop=[&](uint8_t* p){assert(p==storage);++releases;};
  auto prepare=[&](){return HttpScratch::prepare(slot,allocate,check,drop);};
  assert(!prepare() && !slot && !releases);
  available=true;
  assert(!prepare() && !slot && releases==1);
  first=true;
  assert(!prepare() && !slot && releases==2);
  last=true;
  assert(prepare() && slot && sizeof(slot->bytes)==1024);
  slot->bytes[1023]=77;
  assert(prepare() && allocations==4 && releases==2 && slot->bytes[1023]==77);
  puts("PASS HTTP PSRAM allocation, range, retry and reuse");
}
