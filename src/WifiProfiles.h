#pragma once
#include <stdint.h>
#include <string.h>

namespace radioWifi {
constexpr int slots = 8;
enum class Security : uint8_t { Open, Personal, SAE, Mixed, Unsupported };
inline bool compatible(Security a, Security b) {
  if (a == b) return true;
  return (a == Security::Personal && (b == Security::Mixed || b == Security::SAE)) ||
         (b == Security::Personal && a == Security::Mixed);
}
inline void wipe(void* data, size_t size) {
  volatile uint8_t* p = static_cast<volatile uint8_t*>(data);
  while (size--) *p++ = 0;
}
struct Profile {
  char ssid[33], key[65];
  Security security;
  uint8_t automatic;
  bool matches(const char* name, Security type) const {
    return ssid[0] && !strcmp(ssid,name) && compatible(security,type);
  }
};
inline bool validKey(const Profile& p) {
  const size_t n = strnlen(p.key,sizeof(p.key));
  if (p.security == Security::Open) return n == 0;
  if (p.security >= Security::Unsupported || n < 8 || n > 64) return false;
  for (size_t i=0; i<n; ++i) {
    const char c=p.key[i];
    if (c<32 || c>126) return false;
    if (n==64 && !(('0'<=c && c<='9') || ('a'<=c && c<='f') || ('A'<=c && c<='F'))) return false;
  }
  return true;
}
// One NVS blob per generation. Never mix a new SSID with an old password.
struct Profiles {
  uint32_t magic, sequence;
  int8_t last;
  uint8_t automatic, eraseLegacy, reserved;
  Profile list[slots];
  uint32_t checksum;
  void init() {
    memset(this,0,sizeof(*this));
    magic=0x41574301; automatic=1; last=-1;
  }
  void import(const Profile& legacy) {
    if (!legacy.ssid[0]) return;
    list[0]=legacy;
    list[0].automatic=1;
    list[0].security=legacy.key[0]?Security::Personal:Security::Open;
    last=0;
  }
  uint32_t digest() const {
    const auto* bytes=reinterpret_cast<const uint8_t*>(this);
    uint32_t hash=2166136261u;
    for (size_t i=0; i<sizeof(*this)-sizeof(checksum); ++i) hash=(hash^bytes[i])*16777619u;
    return hash;
  }
  bool valid() const {
    if (magic!=0x41574301 || last < -1 || last>=slots || automatic>1 ||
        checksum!=digest()) return false;
    for (auto& p:list)
      if (p.ssid[32] || p.key[64] || p.automatic>1 || p.security>=Security::Unsupported) return false;
    return last<0 || list[last].ssid[0];
  }
  int find(const char* name,Security type) const {
    for(int i=0;i<slots;++i) if(list[i].matches(name,type)) return i;
    return -1;
  }
  int empty() const {
    for(int i=0;i<slots;++i) if(!list[i].ssid[0]) return i;
    return -1;
  }
  int next(unsigned tried) const {
    if (!automatic) return -1;
    for (int j=-1;j<slots;++j) {
      const int i=j<0?last:j;
      if(i>=0 && !(tried&(1u<<i)) && list[i].ssid[0] && list[i].automatic) return i;
    }
    return -1;
  }
  void forget(int i,bool legacy) {
    wipe(&list[i],sizeof(Profile));
    if (last==i) last=-1;
    if (legacy) eraseLegacy=1;
  }
};
static_assert(sizeof(Profiles)==816,"NVS format changed");
inline int newest(const Profiles& a,const Profiles& b) {
  if (!a.valid()) return b.valid()?1:-1;
  return b.valid() && int32_t(b.sequence-a.sequence)>0 ? 1 : 0;
}
} // namespace radioWifi
