#pragma once
#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include <time.h>

namespace remote {
constexpr size_t arenaBytes=112*1024;
constexpr size_t taskBytes=7168;
constexpr uint32_t deadlineMs=35000;
constexpr unsigned stackFloor=2048;
// Retain .56's 16/8 KiB scan abort floors. Reserve another 6 KiB for
// the TCB, socket/driver activity and transient coexistence allocations.
inline bool healthy(size_t available,size_t largest) {
  return available>=16*1024 && largest>=8*1024;
}
enum class Admission { Ok, Invalid, Core, Busy, Internal, Block, External, Task };
inline Admission admission(size_t available,size_t largest,size_t external) {
  if(available<taskBytes+22*1024) return Admission::Internal;
  if(largest<taskBytes+2048) return Admission::Block;
  if(external<arenaBytes+65536) return Admission::External;
  return Admission::Ok;
}
inline bool admit(size_t available,size_t largest,size_t external) {
  return admission(available,largest,external)==Admission::Ok;
}
inline const char* reason(Admission a) {
  switch(a) {
    case Admission::Invalid:return "invalid";
    case Admission::Core:return "core";
    case Admission::Busy:return "busy";
    case Admission::Internal:return "internal-heap";
    case Admission::Block:return "internal-block";
    case Admission::External:return "psram-block";
    case Admission::Task:return "task-create";
    default:return "ok";
  }
}
inline bool isolated(uintptr_t owner,uintptr_t caller,bool isr) {
  return owner && owner==caller && !isr;
}
inline size_t checkedBytes(size_t count,size_t size) {
  return size && count<=arenaBytes/size?count*size:0;
}
inline bool expired(uint32_t now,uint32_t started,uint32_t limit=deadlineMs) {
  return uint32_t(now-started)>=limit;
}
// Test-local SNTP time. No system clock, timezone, RTC or periodic worker changes.
// Require unicast server response, synchronized stratum and exact request nonce.
inline uint32_t ntpTime(const uint8_t* packet,size_t n,const uint8_t* nonce) {
  if(n!=48 || (packet[0]>>6)==3 || (packet[0]&7)!=4 ||
     ((packet[0]>>3)&7)!=4 || !packet[1] || packet[1]>15 ||
     memcmp(packet+24,nonce,8)) return 0;
  uint32_t seconds=0;
  for(int i=40;i<44;++i) seconds=(seconds<<8)|packet[i];
  if(!seconds) return 0;
  uint32_t utc=seconds-2208988800u;
  // Reject stale pre-release time and overflow of this SDK's signed time_t.
  return utc>=1797120000u && utc<=2147483600u?utc:0;
}
// mbedTLS 2.x on this SDK has no HAVE_TIME_DATE. Do not use its no-op
// x509_time_is_past/future helpers. Compare every verified depth in UTC.
template<class Date> int compare(const Date& d,const struct tm& utc) {
  if(d.year!=utc.tm_year+1900) return d.year-(utc.tm_year+1900);
  if(d.mon!=utc.tm_mon+1) return d.mon-(utc.tm_mon+1);
  if(d.day!=utc.tm_mday) return d.day-utc.tm_mday;
  if(d.hour!=utc.tm_hour) return d.hour-utc.tm_hour;
  if(d.min!=utc.tm_min) return d.min-utc.tm_min;
  return d.sec-utc.tm_sec;
}
template<class Date> uint32_t verifyDates(const Date& from,const Date& to,
    const struct tm& utc,uint32_t flags,uint32_t future,uint32_t past) {
  if(compare(from,utc)>0) flags|=future;
  if(compare(to,utc)<0) flags|=past;
  return flags;
}
}
