#pragma once
#include <atomic>
#include <stdint.h>
#include <string.h>
#include "WifiProfiles.h"
#include "RemoteTiming.h"
#include "RemoteProfile.h"
class PeriodicReport;

namespace remote {
constexpr char host[]="radio.jdemak.com";

struct Credentials {
  char user[65],secret[65];
  static bool validField(const char (&s)[65],bool username) {
    for(unsigned i=0;i<65;++i) {
      if(!s[i]) return i>0;
      if(s[i]<32 || s[i]>126 || (username && s[i]==':')) return false;
    }
    return false;
  }
  bool valid() const {return validField(user,true) && validField(secret,false);}
  bool same(const Credentials& b) const {return !memcmp(this,&b,sizeof(b));}
  void clear() {radioWifi::wipe(this,sizeof(*this));}
};

// The single worker receives a private copy. No references to editable fields.
struct Probe {
  std::atomic<Result> state{Result::Idle};
  std::atomic<bool> stop{false};
  Credentials input{};
  unsigned stations=0;
  // loopTask samples this marker only, never live worker counters.
  std::atomic<Stage> observed{Stage::Start};
  void cleanup(Result result,uint32_t now) {
    observed.store(Stage::Cleanup);
    timing.cleanup(result,now);
  }
  Timing timing{};
  Summary pending{};
  Profile profile{},frozen{};
  bool emit(PeriodicReport* out);
  bool reject(Admission why);
  bool start(const Credentials&);
  bool running() const {return state.load()==Result::Running;}
  Result poll() {
    const Result r=state.load(std::memory_order_acquire);
    if(r==Result::Running || r==Result::Idle) return r;
    if(!reap()) return Result::Running;
    if(stop.load()) stations=0;
    state.store(Result::Idle);
    return stop.load()?Result::Cancelled:r;
  }
  void cancel() {stop.store(true);}
  void finish(Result r) {
    input.clear();
    if(r!=Result::Success) stations=0;
    state.store(r); // release input and stations to loopTask as the last access
  }
 private:
  bool reap();
};

// User edits are provisional until a successful test and explicit Save.
struct Editor {
  Credentials draft{};
  char field[65]={};
  bool user=false,verified=false;
  bool userEdited=false,secretEdited=false;
  void edit(bool username) {
    user=username;
    memcpy(field,user?draft.user:draft.secret,sizeof(field));
  }
  void discard() {radioWifi::wipe(field,sizeof(field));}
  bool accept() {
    if(!Credentials::validField(field,user)) return false;
    auto dest=user?draft.user:draft.secret;
    if(strcmp(dest,field)) {
      verified=false;
      if(user) userEdited=true;
      else secretEdited=true;
    }
    memcpy(dest,field,sizeof(field));
    discard();
    return true;
  }
  void saved() {userEdited=secretEdited=false;}
  void clearedSaved() {
    // Clear only fields inherited from NVS. Unsaved edits belong to this screen.
    if(!userEdited) radioWifi::wipe(draft.user,sizeof(draft.user));
    if(!secretEdited) radioWifi::wipe(draft.secret,sizeof(draft.secret));
    verified=false;
  }
  void reset() {draft.clear();discard();user=verified=userEdited=secretEdited=false;}
};

inline const char* status(Result r) {
  switch(r) {
    case Result::Success:return "Verified";
    case Result::Cancelled:return "Cancelled";
    case Result::Memory:return "Low memory. Retry later";
    case Result::Clock:return "Time unavailable";
    case Result::Dns:return "DNS failed";
    case Result::Tcp:return "Connection failed";
    case Result::Security:return "TLS verification failed";
    case Result::Redirect:return "Redirect rejected";
    case Result::Auth:return "Authentication failed";
    case Result::Protocol:return "Invalid catalogue";
    case Result::Timeout:return "Test timed out";
    case Result::Allocator:return "TLS memory check failed";
    default:return "Test failed";
  }
}
}
