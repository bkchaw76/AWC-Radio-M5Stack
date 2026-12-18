#pragma once
#include "BtDevices.h"

namespace radioBt {
enum class Method : uint8_t { None, Compare, Consent, Show, Enter, Pin, Pin16 };
enum class Reply : uint8_t { Wait, Yes, No, Expired };
enum class Search : uint8_t { Unknown, Looking, Found, Failed, Busy };
enum class Stage : uint8_t { Page, Services, Pairing, Profile, Media, Playing, Failed,
                             Cancelled, Rejected, Expired, Lost, Api, Timeout, AuthError, ReplyError, Bonded };
inline void wipe(void* data,size_t len){
  auto p=static_cast<volatile uint8_t*>(data);
  while(len--)*p++=0;
}
struct Challenge {
  unsigned id=0,attempt=0,since=0,number=0;
  Method method=Method::None;
  Address peer;
  bool valid() const {return id!=0;}
  bool expired(unsigned now) const {return now-since>=25000;}
};
// BTC and decoder access only under the existing short signal lock.
// Bluedroid's positive confirmation is asynchronous. Authorize precisely
// one delivery for this attempt, including for headless Just Works peers.
struct PairGate {
  Challenge pending;
  unsigned serial=0,attempt=0,approved=0,at=0;
  Method observed=Method::None;
  Search search=Search::Unknown;
  bool closed=true;
  void close(){pending={};approved=0;closed=true;}
  void begin(unsigned n){close();attempt=n;observed=Method::None;search=Search::Unknown;closed=false;}
  bool ask(Address peer,Method m,unsigned value,unsigned now){
    if(closed || !attempt || !peer.valid() || pending.valid() || approved ||
       m==Method::None || value>999999)return false;
    if(!++serial)++serial;
    observed=m;
    pending.peer=peer;pending.attempt=attempt;pending.id=serial;
    pending.method=m;pending.number=value;pending.since=now;
    return true;
  }
  bool answer(const Challenge& c,bool accept,unsigned now){
    if(closed || !c.valid() || pending.id!=c.id || c.attempt!=attempt ||
       pending.peer!=c.peer || (accept && pending.expired(now)))return false;
    pending={};
    if(!accept)close();
    else if(c.method==Method::Compare || c.method==Method::Consent){
      approved=attempt;at=now;
    }
    return true;
  }
  bool consume(unsigned now){
    const bool ok=approved && approved==attempt && !closed && now-at<2000;
    approved=0;
    return ok;
  }
};

// Private editor never enters attempt records, logs, or saved device NVS.
struct Editor {
  Challenge c;
  uint8_t digits[16]{};
  unsigned used=0,choice=0,shown=0;
  bool released=false;
  bool entering() const {
    return c.method==Method::Enter || c.method==Method::Pin || c.method==Method::Pin16;
  }
  bool full() const {return used>=(c.method==Method::Enter?6u:16u);}
  bool complete() const {return c.method==Method::Pin?used>0:full();}
  unsigned passkey() const {
    unsigned value=0;
    for(unsigned i=0;i<used;++i)value=value*10+unsigned(digits[i]-'0');
    return value;
  }
  void clear(){wipe(digits,sizeof(digits));c={};used=choice=shown=0;released=false;}
  void start(const Challenge& request){clear();c=request;}
  Reply input(unsigned now,bool left,bool right,bool apply,bool cancel){
    if(!c.valid())return Reply::Wait;
    if(c.expired(now))return Reply::Expired;
    if(cancel)return Reply::No;
    if(left || right){
      unsigned count=entering()?13:2;
      choice=(choice+(left?count-1:1))%count;
      return Reply::Wait;
    }
    if(!apply || c.method==Method::Show)return Reply::Wait;
    if(!entering())return choice==1?Reply::Yes:Reply::No;
    if(choice==12)return Reply::No;
    if(choice==11)return complete()?Reply::Yes:Reply::Wait;
    if(choice==10){
      if(used)digits[--used]=0;
    }else if(!full()){
      digits[used++]=uint8_t('0'+choice);
      if(full())choice=11;
    }
    return Reply::Wait;
  }
};

inline const char* methodName(Method m){
  switch(m){
    case Method::Compare:return "CFM / Compare";
    case Method::Consent:return "Just Works";
    case Method::Show:return "Notify / Show";
    case Method::Enter:return "Key / Input";
    case Method::Pin:return "Legacy PIN";
    case Method::Pin16:return "PIN 16";
    default:return "No event";
  }
}
inline const char* stageName(Stage s){
  switch(s){
    case Stage::Page:return "Paging";
    case Stage::Services:return "SDP search";
    case Stage::Pairing:return "Pairing";
    case Stage::Profile:return "A2DP open";
    case Stage::Media:return "Wait media";
    case Stage::Playing:return "Playing";
    case Stage::Failed:return "Failed";
    case Stage::Cancelled:return "Cancelled";
    case Stage::Rejected:return "Rejected";
    case Stage::Expired:return "Pair timeout";
    case Stage::Lost:return "Link down";
    case Stage::Api:return "API error";
    case Stage::Timeout:return "App timeout";
    case Stage::AuthError:return "Auth failed";
    case Stage::ReplyError:return "Reply error";
    case Stage::Bonded:return "Bond saved";
    default:return "Unknown";
  }
}

// Fixed, credential-free SD format. No pointers, challenge values or PINs.
struct Attempt {
  uint32_t seq=0,n=0,elapsed=0;
  int32_t aclMs=-1;
  int16_t acl=-1,auth=-1,reason=-1,disc=-1;
  Method method=Method::None;
  Stage stage=Stage::Page;
  Search search=Search::Unknown;
  uint8_t quiet=0,linked=0,started=0;
  int8_t bonded=-1;
  uint8_t reserved=0;
  char name[64]{};
  uint32_t check=0;
  uint32_t digest() const {
    uint32_t h=2166136261u;
    auto data=reinterpret_cast<const uint8_t*>(this);
    for(size_t i=0;i<offsetof(Attempt,check);++i)h=(h^data[i])*16777619u;
    return h;
  }
  bool valid() const {return seq && n && !name[63] && check==digest();}
};
static_assert(sizeof(Attempt)==100,"SD log layout");
struct Archive {
  enum : unsigned { Count=20 };
  Attempt slots[Count];
  unsigned last=0;
  void recover(){
    last=0;
    for(unsigned i=0;i<Count;++i){
      auto& a=slots[i];
      if(!a.valid() || (a.seq-1)%Count!=i)a=Attempt{};
      if(a.seq>last)last=a.seq;
    }
  }
  const Attempt* read(unsigned age) const {
    if(age>=Count || age>=last)return nullptr;
    const auto& a=slots[(last-age-1)%Count];
    return a.seq==last-age?&a:nullptr;
  }
  unsigned store(Attempt& a,bool revise){
    if(!revise || !last)++last;
    a.seq=last;a.check=a.digest();
    unsigned slot=(last-1)%Count;
    slots[slot]=a;
    return slot;
  }
};
} // namespace radioBt
