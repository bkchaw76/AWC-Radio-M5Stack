#include "WifiStore.h"
#include <cassert>
#include <cstdio>
using namespace radioWifi;
int main() {
  mock::failOpen=true;
  Store closed;
  assert(!closed.load() && closed.current.next(0)==-1 && !closed.writable);
  mock::failOpen=false;
  Store s;
  assert(s.load() && s.current.next(0)==0 && mock::legacy);
  Profile p=s.current.list[0];
  assert(validKey(p) && !p.matches(p.ssid,Security::Open));
  assert(s.current.empty()==1);
  Profile candidate=p;
  ++candidate.key[0];
  mock::fail=true;
  assert(!s.save(0,candidate));
  assert(!memcmp(&s.current.list[0],&p,sizeof(p)));
  mock::fail=false;
  assert(s.save(0,candidate));
  mock::records[s.active].checksum^=1;
  Store restored;
  assert(restored.load() && !memcmp(&restored.current.list[0],&p,sizeof(p)));
  for(int i=1;i<slots;++i) {
    p.ssid[0]=char('A'+i);
    assert(restored.save(i,p));
  }
  assert(restored.current.empty()<0 && restored.current.next(0)==7);
  assert(restored.current.next(1u<<7)==0);
  restored.edit=restored.current;
  restored.edit.list[7].automatic=0;
  assert(restored.commit() && restored.current.next(0)==0);
  restored.edit=restored.current;
  restored.edit.automatic=0;
  assert(restored.commit() && restored.current.next(0)==-1);
  for(int i=0;i<slots;++i) assert(restored.forget(i));
  assert(!mock::legacy);
  // Simulate loss of power after commit but before removing legacy keys.
  auto& newestRecord=mock::records[restored.active];
  newestRecord.eraseLegacy=1;
  newestRecord.checksum=newestRecord.digest();
  mock::legacy=true;
  Store empty;
  assert(empty.load() && empty.current.empty()==0 && !mock::legacy);
  assert(empty.current.next(0)==-1);
  // Simulate power loss between the deletion and legacy key cleanup.
  mock::exist[0]=mock::exist[1]=false;
  mock::legacy=true;
  Store erase;
  assert(erase.load());
  mock::failErase=true;
  assert(!erase.forget(0) && erase.current.next(0)==-1);
  mock::failOpen=true;
  Store blocked;
  assert(!blocked.load() && blocked.current.next(0)==-1);
  mock::failOpen=false;
  mock::failRead=true;
  assert(!blocked.load() && blocked.current.next(0)==-1);
  mock::failRead=false;
  mock::failErase=false;
  assert(blocked.load() && !mock::legacy && blocked.current.next(0)==-1);
  for(unsigned mode=0;mode<2;++mode) {
    assert(blocked.save(0,p));
    mock::failCommit=mode==0;
    mock::failRead=mode==1;
    // A durable write can precede an error. No stale second edit is safe.
    assert(!blocked.forget(0) && !blocked.writable);
    assert(blocked.current.next(0)==-1 && !blocked.save(1,p));
    mock::failCommit=mock::failRead=false;
    assert(blocked.load() && blocked.current.next(0)==-1);
  }
  Profile open{};
  assert(validKey(open));
  open.security=Security::Personal;
  assert(!validKey(open));
  memset(open.key,'d',64);
  assert(validKey(open));
  open.key[63]='x';
  assert(!validKey(open));
  wipe(&open,sizeof(open));
  assert(!open.key[0]);
  std::puts("PASS migration, eight slots, persistence, partial writes, fallback and forget");
}
