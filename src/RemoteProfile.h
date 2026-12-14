#pragma once
#include <stdint.h>
#include <string.h>

namespace remote {
// POD in the PSRAM-backed Wi-Fi Manager. Wall times include preemption.
// No certificate contents, socket data, credentials or pointers are recorded.
struct Profile {
  struct Row {
    uint32_t calls,us,longest,rxUs,txUs,alloc,freed,reads,writes;
  };
  static constexpr unsigned unknown=18; // pinned TLS 1.2 states 0..17
  Row rows[unknown+1];
  uint32_t state,initialAlloc,initialFree,slowFrom,slowTo,slowUs;
  uint32_t requested,sizes[4],sampleA,sampleF,allocUs,freeUs,largeUs,suite;
  bool inside;
  void reset() {memset(this,0,sizeof(*this));}
  Row& row() {return rows[state<unknown?state:unknown];}
  void beginStep(unsigned before,unsigned a,unsigned f) {
    state=before;
    initialAlloc=a;
    initialFree=f;
    inside=true;
  }
  void socketTime(bool read,uint32_t us) {
    if(inside) (read?row().rxUs:row().txUs)+=us;
  }
  void finishStep(unsigned after,uint32_t us,unsigned a,unsigned f,bool read,bool write) {
    inside=false;
    Row& r=row();
    ++r.calls;
    r.us+=us;
    r.alloc+=a-initialAlloc;
    r.freed+=f-initialFree;
    r.reads+=read;
    r.writes+=write;
    if(us>r.longest) r.longest=us;
    if(us>slowUs) {slowFrom=state;slowTo=after;slowUs=us;}
  }
  void allocation(uint32_t n,bool sampled,uint32_t elapsed) {
    requested+=n;
    ++sizes[n<=64?0:n<=256?1:n<16384?2:3];
    if(n>=16384) largeUs+=elapsed;
    else if(sampled) {++sampleA;allocUs+=elapsed;}
  }
  template<class Sink> void print(Sink& out) const {
    out.printf("[TLS SLOW] from=%u to=%u us=%u suite=0x%04x\n",
      unsigned(slowFrom),unsigned(slowTo),unsigned(slowUs),unsigned(suite));
    out.printf("[TLS SIZE] bytes=%u bins=%u/%u/%u/%u\n",unsigned(requested),
      unsigned(sizes[0]),unsigned(sizes[1]),unsigned(sizes[2]),unsigned(sizes[3]));
    out.printf("[TLS SAMPLE] count/us alloc=%u/%u free=%u/%u large_us=%u\n",
      unsigned(sampleA),unsigned(allocUs),unsigned(sampleF),unsigned(freeUs),unsigned(largeUs));
    for(unsigned i=0;i<=unknown;++i) {
      const Row& r=rows[i];
      if(!r.calls) continue;
      out.printf("[TLS STATE] id=%u n=%u us=%u max=%u rx/tx=%u/%u a/f=%u/%u want=%u/%u\n",
        i,unsigned(r.calls),unsigned(r.us),unsigned(r.longest),unsigned(r.rxUs),unsigned(r.txUs),
        unsigned(r.alloc),unsigned(r.freed),unsigned(r.reads),unsigned(r.writes));
    }
  }
};
static_assert(sizeof(Profile)<=800,"Bound PSRAM handshake counters");
}
