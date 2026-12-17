#pragma once
#include "BtPairing.h"
#include <atomic>
namespace radioBt {
// Both rings live in Runtime in PSRAM. One decoder producer and one
// display consumer. No lock spans a file operation or display transfer.
static portMUX_TYPE journalMux=portMUX_INITIALIZER_UNLOCKED;
struct Journal {
  Attempt live;
  Attempt pending[Archive::Count];
  Archive disk;
  Attempt work;
  std::atomic<bool> dirty{false};
  std::atomic<unsigned> audioGood{0};
  unsigned head=0,tail=0,lastWritten=0,next=0,sampled=0,revision=0;
  bool loaded=false,failed=false;
  void enqueue(){
    if(!live.n)return;
    portENTER_CRITICAL(&journalMux);
    if(head!=tail && pending[(head-1)%Archive::Count].n==live.n)
      pending[(head-1)%Archive::Count]=live;
    else{
      pending[head++%Archive::Count]=live;
      if(head-tail>Archive::Count)++tail;
    }
    ++revision;
    dirty=true;
    portEXIT_CRITICAL(&journalMux);
  }
  // Display owner only. Repeated changes to one attempt revise that
  // slot, even if ACL teardown arrives after the first successful write.
  void service(unsigned now,bool viewing){
    if((!dirty && (loaded || !viewing)) || (next && int32_t(now-next)<0))return;
    next=now+3000;
    if(!displayCacheReady()){failed=true;return;}
    const char* path="/BTLOG47.BIN";
    if(!loaded){
      const auto got=readDisplayCache(path,reinterpret_cast<uint8_t*>(disk.slots),sizeof(disk.slots));
      if(got)disk.recover();
      loaded=true;next=now+100;return;
    }
    portENTER_CRITICAL(&journalMux);
    const unsigned pos=tail,version=revision;
    work=pending[pos%Archive::Count];
    portEXIT_CRITICAL(&journalMux);
    const bool update=work.n==lastWritten;
    const unsigned offset=(update?disk.last-1:disk.last)%Archive::Count;
    work.seq=disk.last+unsigned(!update);
    work.check=work.digest();
    if(!writeDisplayRecord(path,offset*sizeof(work),reinterpret_cast<const uint8_t*>(&work),sizeof(work))){
      failed=true;return;
    }
    failed=false;
    disk.store(work,update);
    lastWritten=work.n;
    portENTER_CRITICAL(&journalMux);
    if(tail==pos && version==revision)++tail;
    dirty=tail!=head;
    portEXIT_CRITICAL(&journalMux);
    next=millis()+500;
  }
};
}
