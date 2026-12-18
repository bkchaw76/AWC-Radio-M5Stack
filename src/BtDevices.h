#pragma once
#include <stdint.h>
#include <stddef.h>
#include <string.h>

namespace radioBt {
constexpr unsigned maxSaved=8, maxResults=16;
struct Address {
  uint8_t bytes[6]{};
  bool operator==(const Address& other) const {return !memcmp(bytes,other.bytes,6);}
  bool operator!=(const Address& other) const {return !(*this==other);}
  bool valid() const {return *this!=Address{};}
};
inline Address address(const uint8_t* src) {
  Address a;
  memcpy(a.bytes,src,6);
  return a;
}
struct Device {
  Address id;
  char name[64]{};
  void rename(const uint8_t* data,size_t length) {
    if(!data || !length || !*data)return;
    size_t n=0;
    while(n<length && n<sizeof(name)-1 && data[n])++n;
    if(n<length)while(n && (data[n]&0xc0)==0x80)--n;
    for(size_t i=0;i<n;++i)name[i]=data[i]<32 || data[i]==127?'?':char(data[i]);
    name[n]=0;
  }
};
struct Store {
  uint8_t version=1, enabled=0, count=0;
  Address last;
  Device devices[maxSaved]{};
  int find(Address id) const {
    for(unsigned i=0;i<count;++i)if(devices[i].id==id)return int(i);
    return -1;
  }
  bool valid() const {
    if(version!=1 || count>maxSaved || enabled>1)return false;
    for(unsigned i=0;i<count;++i)
      if(!devices[i].id.valid() || devices[i].name[63] || find(devices[i].id)!=int(i))return false;
    return !last.valid() || find(last)>=0;
  }
  bool remember(const Device& dev) {
    int i=find(dev.id);
    if(i<0){
      if(count>=maxSaved)return false;
      i=int(count++);
    }
    bool changed=last!=dev.id || devices[i].id!=dev.id;
    devices[i].id=last=dev.id;
    if(*dev.name && strcmp(dev.name,devices[i].name)){
      memcpy(devices[i].name,dev.name,sizeof(dev.name));
      changed=true;
    }
    return changed;
  }
  bool forget(Address id) {
    int i=find(id);
    if(i<0)return false;
    if(last==id)last={};
    for(unsigned j=unsigned(i)+1;j<count;++j)devices[j-1]=devices[j];
    devices[--count]=Device{};
    return true;
  }
};

// Classic inquiry may deliver CoD, EIR and BDNAME in separate events.
// UUID 0x110b is Audio Sink. Devices omitting service UUIDs are candidates
// until the stack's A2DP source SDP/connect transaction confirms the sink.
struct Finding {
  Device device;
  bool candidate=false,sink=false,complete=false;
  void cod(uint32_t c) {
    const unsigned minor=(c>>2)&63;
    candidate=((c>>8)&31)==4 && ((c&0x40000u) || minor==1 || minor==2 ||
              minor==4 || minor==5 || minor==6 || minor==7 || minor==8 || minor==10);
  }
  void eir(const uint8_t* p,size_t n) {
    while(n && *p && size_t(*p)<n) {
      const size_t step=size_t(p[0])+1;
      if(p[1]==2 || p[1]==3){
        if(p[1]==3)complete=true;
        for(size_t i=2;i+1<step;i+=2)if(p[i]==0x0b && p[i+1]==0x11)sink=true;
      }else if(p[1]==9 || (p[1]==8 && !*device.name))device.rename(p+2,step-2);
      p+=step;n-=step;
    }
  }
};
struct List {
  Device rows[maxSaved+maxResults]{};
  bool seen[maxSaved+maxResults]{};
  Device earlyName[6]{};
  unsigned nextName=0;
  unsigned count=0;
  void reset(const Store& saved) {
    nextName=0;
    count=saved.count;
    for(unsigned i=0;i<count;++i)rows[i]=saved.devices[i];
    memset(seen,0,sizeof(seen));
  }
  int find(Address id) const {
    for(unsigned i=0;i<count;++i)if(rows[i].id==id)return int(i);
    return -1;
  }
  bool add(const Finding& f,unsigned saved) {
    if(!f.device.id.valid())return false;
    int i=find(f.device.id);
    if(i<0){
      if(count>=saved+maxResults || count>=maxSaved+maxResults)return false;
      if(!f.sink && (f.complete || !f.candidate)){
        if(*f.device.name)earlyName[nextName++%6]=f.device;
        return false;
      }
      i=int(count++);
      rows[i]=f.device;
      if(!*rows[i].name)for(unsigned k=0;k<6 && k<nextName;++k){
        const auto& known=earlyName[(nextName-1-k)%6];
        if(known.id==f.device.id){rows[i]=known;break;}
      }
    }
    if(*f.device.name)rows[i]=f.device;
    seen[i]=true;
    return true;
  }
};

enum class Phase : uint8_t { Idle, Searching, Cancelling, Dialing, Linked, Closing, Removing };
enum class Op : uint8_t { None, Scan, Cancel, Connect, Disconnect, Remove };
// IDF 4.4.7 btc_dm_acl_link_stat ORs the controller code with 0x100.
// Keep missing events distinct from success. Never infer status from duration.
inline int hci(unsigned status) {
  return (status & ~255u)==0x100u ? int(status&255u) : -1;
}
struct LinkEvidence {
  int acl=-1,reason=-1,auth=-1,disc=-1;
  uint32_t aclAt=0,linkedAt=0,startedAt=0;
  bool sawLink=false,sawMedia=false;
  bool acceptAcl(int code,uint32_t at){
    if(acl>=0 || code<0)return false;
    acl=code;aclAt=at;return true;
  }
  void connected(uint32_t at){
    if(!sawLink){sawLink=true;linkedAt=at;}
  }
  void started(uint32_t at){
    if(sawLink && !sawMedia){sawMedia=true;startedAt=at;}
  }
  const char* termination(bool intentional,bool speaker) const {
    if(intentional)return speaker?"speaker":"local-request";
    if(reason==0x15)return "peer-power-off";
    if(reason==0x13)return "remote-close";
    if(reason==0x08)return "link-timeout";
    return "unexpected";
  }
  const char* outcome(bool closing,bool timedOut,bool linked) const {
    if(closing)return timedOut?"app-timeout":"cancel";
    if(!linked && acl==4)return "page-timeout";
    if(auth==10)return "peer-down"; // ESP_BT_STATUS_RMT_DEV_DOWN
    if(auth>0)return "auth-failed";
    if(linked && reason==0x15)return "peer-power-off";
    if(linked)return reason==0x13?"remote-close":"link-loss";
    if(acl>=0x0d && acl<=0x0f)return "remote-reject";
    if(acl>0)return "controller";
    return acl==0?"profile-failed":"no-acl-status";
  }
};
struct Policy {
  Store saved;
  List list;
  Phase phase=Phase::Idle;
  Device target,current;
  Address erase,pairOnly;
  bool pendingScan=false,dirty=false,manual=false,resumeAfterBrowse=false;
  unsigned attempts=0,losses=0,connections=0,retries=0,stopRetries=0;
  uint32_t since=0,retryAt=0;
  bool waiting=false,removingOther=false,timedOut=false;
  uint32_t removalStarted=0;
  const char* notice="";
  bool scanning() const {return phase==Phase::Searching || phase==Phase::Cancelling;}
  bool desired() const {
    return saved.enabled && !pendingScan && target.id.valid() && target.id==current.id && erase!=current.id;
  }
  bool active() const {return phase==Phase::Linked && desired();}
  bool handoff(bool connectedNow,bool started) const {return active() && connectedNow && started;}
  void restore() {
    list.reset(saved);
    const int i=saved.find(saved.last);
    if(saved.enabled && i>=0)target=saved.devices[i];
  }
  void power(bool on) {
    if(on!=bool(saved.enabled))dirty=true;
    pairOnly={};saved.enabled=on;retries=0;
    pendingScan=waiting=manual=resumeAfterBrowse=false;
    target={};notice="";
    const int i=saved.find(saved.last);
    if(on && i>=0)target=saved.devices[i];
  }
  void scan() {
    if(!saved.enabled || erase.valid() || scanning() || pendingScan)return;
    pairOnly={};pendingScan=true;resumeAfterBrowse=resumeAfterBrowse || target.id.valid();target={};manual=false;
    waiting=false;notice="Preparing scan";
  }
  void cancelScan(bool leave) {
    pendingScan=false;
    if(leave && resumeAfterBrowse && saved.enabled){
      const int i=saved.find(saved.last);
      if(i>=0)target=saved.devices[i];
      resumeAfterBrowse=false;
    }
  }
  void choose(Device dev,bool dedicated=false) {
    if(!saved.enabled || erase.valid())return;
    if(saved.find(dev.id)<0 && saved.count>=maxSaved){notice="Saved list full";return;}
    if(current.id==dev.id && (dedicated || pairOnly.valid())){notice="Disconnect first";return;}
    pairOnly=dedicated?dev.id:Address{};
    target=dev;manual=true;retries=0;pendingScan=waiting=resumeAfterBrowse=false;notice="";
  }
  void disconnect() {
    pairOnly={};target={};manual=waiting=pendingScan=resumeAfterBrowse=false;notice="";
  }
  bool checkPairKey(int stored){
    if(!target.id.valid() || pairOnly!=target.id || stored==0)return true;
    disconnect();notice=stored>0?"Bond exists - Connect":"Cannot check bond";
    return false;
  }
  // Dedicated bonding never implies an audio link. Preserve a new target
  // if the operator chose another peer while cancellation was in flight.
  void finishPair(bool success){
    if(desired() && phase==Phase::Dialing){
      if(success)dirty=saved.remember(current) || dirty;
      disconnect();
      notice=success?"Bond saved - Connect":"Pair failed - see Diagnostics";
    }
    current={};phase=Phase::Idle;
  }
  void forget(Address id) {
    if(erase.valid() || !id.valid() || (saved.find(id)<0 && list.find(id)<0))return;
    erase=id;
    if(target.id==id)disconnect();
    pendingScan=false;
    notice="Forgetting";
  }
  void removed(bool ok) {
    if(phase!=Phase::Removing && !removingOther)return;
    if(ok){
      dirty=saved.forget(erase) || dirty;
      list.reset(saved);
    }
    notice=ok?"Forgotten":"Forget failed";
    erase={};
    if(!removingOther)phase=Phase::Idle;
    removingOther=false;
  }
  void stopped() {
    if(!scanning())return;
    phase=Phase::Idle;
    if(pendingScan)notice="Scan complete";
    pendingScan=false;
  }
  void failure(uint32_t now,const char* why,unsigned spread=0) {
    notice=why;
    if(manual){target={};manual=false;}
    else if(target.id.valid()){
      retryAt=now+(retries<2?(3000u<<retries):9000u)+spread%1000;
      if(retries<3)++retries;
      waiting=true;
    }
  }
  void gone(uint32_t now,int acl=-1,unsigned spread=0) {
    if(phase==Phase::Linked && desired()){
      ++losses;failure(now,"Link lost",spread);
    }else if(phase==Phase::Dialing && desired()){
      // Only retry a manual request on a confirmed controller page timeout.
      // Keep automatic reconnect's capped backoff. Vary the retry phase.
      if(manual && acl==4 && retries<2){
        retryAt=now+(3000u<<retries)+spread%1000;
        ++retries;
        waiting=true;notice="Retrying";
      }else failure(now,"Connection failed",spread);
    }
    current={};phase=Phase::Idle;
  }
  void linked(uint32_t now) {
    if(phase!=Phase::Dialing || !desired())return;
    phase=Phase::Linked;since=now;manual=waiting=false;retries=0;++connections;
    dirty=saved.remember(current) || dirty;
    notice="";
  }
  Op poll(uint32_t now,bool ready,bool allow,bool started) {
    const uint32_t age=now-since;
    if(removingOther && now-removalStarted>=8000)removed(false);
    if(phase==Phase::Searching && (!pendingScan || !allow || age>=12000)){
      if(pendingScan)notice=allow?"Scan timeout":"Scan paused";
      pendingScan=false;phase=Phase::Cancelling;since=now;stopRetries=0;return Op::Cancel;
    }
    if(phase==Phase::Cancelling){
      if(age>=3000 && stopRetries<2){++stopRetries;since=now;notice="Waiting for stop";return Op::Cancel;}
      return Op::None; // only GAP STOPPED releases the discovery fence
    }
    if(phase==Phase::Closing){
      if(age>=5000 && stopRetries<3){++stopRetries;since=now;notice="Waiting for link";return Op::Disconnect;}
      return Op::None;
    }
    if(phase==Phase::Removing){
      if(age>=8000)removed(false);
      return Op::None;
    }
    if(phase==Phase::Linked || phase==Phase::Dialing){
      if(phase==Phase::Linked && started)since=now;
      if(phase==Phase::Linked && desired() && erase.valid() && !removingOther){
        removingOther=true;removalStarted=now;return Op::Remove;
      }
      if(desired() && now-since<22000)return Op::None;
      timedOut=desired();
      if(timedOut)failure(now,phase==Phase::Linked?"Media timeout":"Connect timeout");
      phase=Phase::Closing;since=now;stopRetries=0;return Op::Disconnect;
    }
    if(phase!=Phase::Idle || !ready)return Op::None;
    if(removingOther)return Op::None;
    if(erase.valid()){phase=Phase::Removing;since=now;return Op::Remove;}
    if(!allow || !saved.enabled)return Op::None;
    if(pendingScan){phase=Phase::Searching;since=now;list.reset(saved);return Op::Scan;}
    if(!target.id.valid() || (waiting && int32_t(now-retryAt)<0))return Op::None;
    current=target;timedOut=false;phase=Phase::Dialing;since=now;waiting=false;++attempts;notice="";
    return Op::Connect;
  }
};
} // namespace radioBt
