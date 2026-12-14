#pragma once
#include "RemotePolicy.h"

namespace remote {
enum class Result : unsigned {Idle,Running,Success,Cancelled,Memory,Clock,Dns,
                              Tcp,Security,Redirect,Auth,Protocol,Timeout,Allocator};
enum class Stage : unsigned { Start, TimeDns, Ntp, RadioDns, Tcp, Setup, Handshake,
                              Send, Receive, Json, Cleanup, Done };
inline const char* label(Stage s) {
  static const char* const names[]={"start","ntp-dns","ntp","dns","tcp","setup",
      "handshake","send","receive","json","cleanup","done"};
  return names[unsigned(s)];
}

// Attempts count actual outgoing A2DP API calls, including rejected calls.
struct LinkSample {
  uint32_t generations;
  bool connected,started;
  uint32_t attempts,retired;
};
LinkSample sampleLink();

// Elapsed milliseconds, including preemption. Wait counters overlap stage times.
// Owned by the one worker until finish publishes, never stored on its stack.
struct Timing {
  uint32_t began=0,at=0,ms[unsigned(Stage::Done)]={};
  Stage stage=Stage::Start,firstStage=Stage::Done,deadlineStage=Stage::Done;
  Result first=Result::Idle,raw=Result::Idle;
  uint32_t steps=0,progress=0,state=0,maxStep=0,maxWake=0,late=0;
  uint32_t polls=0,waitMs=0,wantRead=0,wantWrite=0,readMs=0,writeMs=0,rx=0;
  LinkSample btStart{},btEnd{};
  void begin(uint32_t now,LinkSample bt) {
    began=at=now;
    btStart=bt;
  }
  uint32_t connections() const {return btEnd.generations-btStart.generations;}
  uint32_t attempts() const {return btEnd.attempts-btStart.attempts;}
  uint32_t retired() const {return btEnd.retired-btStart.retired;}
  uint32_t losses() const {return connections()+unsigned(btStart.connected)-unsigned(btEnd.connected)-retired();}
  bool deadline(uint32_t now) {
    if(!expired(now,began)) return false;
    if(deadlineStage==Stage::Done) deadlineStage=stage;
    return true;
  }
  void enter(Stage next,uint32_t now) {
    if(deadline(now)) failure(Result::Timeout);
    if(stage!=Stage::Done) ms[unsigned(stage)]+=now-at;
    stage=next;
    at=now;
  }
  void failure(Result r) {
    if(first==Result::Idle && r!=Result::Success && r!=Result::Running) {
      first=r;
      firstStage=stage;
    }
  }
  void cleanup(Result r,uint32_t now) {
    failure(r);
    enter(Stage::Cleanup,now);
  }
  Result complete(Result r,uint32_t now,bool pressure,bool cancelled) {
    raw=r;
    failure(r);
    if(pressure) failure(Result::Memory);
    if(deadline(now) && first==Result::Idle) {
      first=Result::Timeout;
      firstStage=deadlineStage;
    }
    if(cancelled) failure(Result::Cancelled);
    enter(Stage::Done,now);
    if(cancelled) return Result::Cancelled;
    // A cleanup overrun must not replace an earlier failure. Late success
    // never authorizes Save. Retain the raw result and the first failing stage.
    return first==Result::Idle?r:first;
  }
  void step(unsigned before,unsigned after,uint32_t elapsed) {
    ++steps;
    if(before!=after) ++progress;
    state=after;
    if(elapsed>maxStep) maxStep=elapsed;
  }
  enum Wait { Yield, SocketPoll, Read, Write };
  void waited(Wait kind,uint32_t requested,uint32_t elapsed) {
    uint32_t excess=elapsed>requested?elapsed-requested:0;
    if(excess>maxWake) maxWake=excess;
    late+=excess;
    if(kind==SocketPoll) {++polls;waitMs+=elapsed;}
    if(kind==Read) {++wantRead;readMs+=elapsed;}
    if(kind==Write) {++wantWrite;writeMs+=elapsed;}
  }
};

// Frozen on loopTask after the worker stops. Only numbers and fixed labels
// cross the report boundary. One pending event, no allocation or retry queue.
struct Summary {
  Timing time{};
  Admission denied=Admission::Ok;
  Result result=Result::Idle;
  unsigned before=0,big=0,external=0,psram=0,low=0,small=0,after=0,block=0;
  unsigned minimum=0,psAfter=0,stack=0,peak=0,alloc=0,freed=0,large=0,failed=0;
  unsigned rows=0,chain=0;
  int code=0;
  bool pressure=false;
  template<class Sink> void print(Sink& out) const {
    if(denied!=Admission::Ok) {
      out.printf("[TLS ADMIT] reject=%s heap=%u/%u block=%u/%u psblock=%u/%u\n",
        reason(denied),before,unsigned(taskBytes+22*1024),big,unsigned(taskBytes+2048),
        external,unsigned(arenaBytes+65536));
      return;
    }
    const Timing& t=time;
    out.printf("[TLS] result=%u code=%d rows=%u depth=%u ms=%u stack=%u stack_ok=%u\n",
      unsigned(result),code,rows,chain,unsigned(t.at-t.began),stack,unsigned(stack>=stackFloor));
    out.printf("[TLS END] raw=%u first=%u stage=%s deadline=%s pressure=%u\n",
      unsigned(t.raw),unsigned(t.first),label(t.firstStage),t.deadlineStage==Stage::Done?"none":label(t.deadlineStage),unsigned(pressure));
    out.printf("[TLS MEM] heap=%u/%u/%u min=%u block=%u/%u/%u ps=%u/%u\n",
      before,low,after,minimum,big,small,block,psram,psAfter);
    out.printf("[TLS ALLOC] peak=%u alloc=%u/%u large=%u fail=%u\n",peak,alloc,freed,large,failed);
    auto ms=[&](Stage s){return unsigned(t.ms[unsigned(s)]);};
    out.printf("[TLS TIME] start=%u ntp_dns=%u ntp=%u dns=%u tcp=%u setup=%u\n",
      ms(Stage::Start),ms(Stage::TimeDns),ms(Stage::Ntp),ms(Stage::RadioDns),ms(Stage::Tcp),ms(Stage::Setup));
    out.printf("[TLS TIME] hs=%u tx=%u rx=%u json=%u cleanup=%u bytes=%u\n",
      ms(Stage::Handshake),ms(Stage::Send),ms(Stage::Receive),ms(Stage::Json),ms(Stage::Cleanup),unsigned(t.rx));
    out.printf("[TLS HS] steps=%u progress=%u state=%u max_step_ms=%u wake_max_ms=%u late_ms=%u\n",
      unsigned(t.steps),unsigned(t.progress),unsigned(t.state),unsigned(t.maxStep),unsigned(t.maxWake),unsigned(t.late));
    out.printf("[TLS WAIT] count/ms poll=%u/%u want_r=%u/%u want_w=%u/%u\n",
      unsigned(t.polls),unsigned(t.waitMs),unsigned(t.wantRead),unsigned(t.readMs),unsigned(t.wantWrite),unsigned(t.writeMs));
    out.printf("[TLS BT] connected=%u/%u started=%u/%u connects=%u losses=%u attempts=%u retired=%u\n",
      unsigned(t.btStart.connected),unsigned(t.btEnd.connected),unsigned(t.btStart.started),
      unsigned(t.btEnd.started),unsigned(t.connections()),unsigned(t.losses()),unsigned(t.attempts()),unsigned(t.retired()));
  }
};
static_assert(sizeof(Summary)<=320,"Keep the TLS event bounded");
}
