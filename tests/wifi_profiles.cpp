#include "WifiStore.h"
#include <cassert>
#include <cstdio>
using namespace radioWifi;
int main() {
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
