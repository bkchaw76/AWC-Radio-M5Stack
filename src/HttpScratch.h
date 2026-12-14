#pragma once
#include <stdint.h>
#include <stddef.h>
#include <new>

// Bootstrap reserves once, then awc-http owns the complete packet scratch.
// No reallocation on reconnect. A failed allocation leaves Buffers retryable.
struct HttpScratch {
  uint8_t bytes[1024];
  template<class Allocate,class External,class Release>
  static bool prepare(HttpScratch*& slot,Allocate allocate,External external,Release release) {
    if(slot) return true;
    auto* p=static_cast<uint8_t*>(allocate(sizeof(HttpScratch)));
    if(!p) return false;
    if(!external(p) || !external(p+sizeof(HttpScratch)-1)) {
      release(p);
      return false;
    }
    slot=new(p) HttpScratch;
    return true;
  }
};
static_assert(sizeof(HttpScratch)==1024,"Keep the HTTP receive size");
