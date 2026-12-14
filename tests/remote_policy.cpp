#include "RemotePolicy.h"
#include <cassert>
#include <cstdio>
using namespace remote;
int main() {
  assert(!admit(20000,13000,250000) && !admit(40000,4096,250000));
  assert(!admit(40000,16000,65536) && admit(38000,16000,250000));
  assert(admit(32768,12288,180224));
  assert(!admit(32767,12288,180224) && !admit(32768,12287,180224));
  assert(healthy(16384,8192) && !healthy(16383,8192) && !healthy(16384,8191));
  assert(!expired(998,UINT32_MAX-1000,2000) && expired(999,UINT32_MAX-1000,2000));
  assert(checkedBytes(2,16384)==32768 && !checkedBytes(SIZE_MAX,2));
  assert(!checkedBytes(0,1) && !checkedBytes(1,arenaBytes+1));
  assert(!isolated(0,0,false) && !isolated(12,1,false));
  assert(isolated(12,12,false) && !isolated(12,12,true));
  struct Date {int year,mon,day,hour,min,sec;};
  Date from{2026,12,14,0,0,0},to{2027,1,1,0,0,0};
  tm utc{};utc.tm_year=126;utc.tm_mon=11;utc.tm_mday=14;
  assert(verifyDates(from,to,utc,8,2,1)==8);
  --utc.tm_mday;assert(verifyDates(from,to,utc,8,2,1)==10);
  utc.tm_year=127;utc.tm_mon=0;utc.tm_mday=1;
  assert(!verifyDates(from,to,utc,0,2,1));
  utc.tm_sec=1;assert(verifyDates(from,to,utc,8,2,1)==9);
  uint8_t packet[48]={0x24,2},nonce[8]={3};
  memcpy(packet+24,nonce,8);
  uint32_t seconds=1800000000u+2208988800u;
  for(int j=0;j<4;++j) packet[40+j]=uint8_t(seconds>>(24-8*j));
  assert(ntpTime(packet,48,nonce)==1800000000u);
  assert(!ntpTime(packet,47,nonce));
  packet[24]^=1;assert(!ntpTime(packet,48,nonce));packet[24]^=1;
  packet[0]|=0xc0;assert(!ntpTime(packet,48,nonce));
  packet[0]=0x24;packet[1]=0;assert(!ntpTime(packet,48,nonce));
  packet[1]=1;memset(packet+40,0,4);assert(!ntpTime(packet,48,nonce));
  puts("PASS memory admission, allocator routing, timeout wrap, UTC and chain flags");
}
