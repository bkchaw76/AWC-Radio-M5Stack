#pragma once
#include <stdint.h>
#include <stddef.h>
#include <atomic>

namespace httpRx {

enum class Mode : unsigned { Stopped, MediaWait, Switching, Fence, Recovery, Prefill, Play };
inline const char* name(Mode m) {
  static const char* const labels[]={"stopped","bt-wait","station","boundary","recovery","prefill","play"};
  return labels[unsigned(m)];
}
struct Context {
  Mode mode;
  uint32_t session,station,output;
  bool same(const Context& b) const {
    return mode==b.mode && session==b.session && station==b.station && output==b.output;
  }
};
inline Mode classify(bool stopped,bool switching,bool fence,bool waiting,bool offline,bool prefill) {
  return stopped?Mode::Stopped:switching?Mode::Switching:fence?Mode::Fence:
         waiting?Mode::MediaWait:offline?Mode::Recovery:prefill?Mode::Prefill:Mode::Play;
}
inline void maximum(uint32_t& v,uint32_t n) {if(n>v)v=n;}
struct Counts {
  uint32_t polls=0,empty=0,wake=0,gap=0,full=0,fence=0,backlog=0,rx=0;
  void add(const Counts& b) {
    polls+=b.polls;empty+=b.empty;full+=b.full;fence+=b.fence;rx+=b.rx;
    maximum(wake,b.wake);maximum(gap,b.gap);maximum(backlog,b.backlog);
  }
};

// Caller serializes short numeric updates and snapshot/reset with one mux.
// Split intentional pauses at each snapshot. Never time opens as empty polls.
struct Meter {
  enum Hold { Off, Receiving, Full, Boundary } mode=Off;
  Counts totals{};
  uint32_t since=0,payloadAt=0;
  void account(uint32_t now) {
    if(mode==Full) totals.full+=now-since;
    if(mode==Boundary) totals.fence+=now-since;
    if(mode==Receiving) maximum(totals.gap,now-payloadAt);
    since=now;
  }
  void enter(Hold next,uint32_t now) {
    if(mode==next)return;
    account(now);
    mode=next;
    payloadAt=now;
  }
  void poll(uint32_t now,unsigned available,unsigned aac) {
    ++totals.polls;
    if(!available) ++totals.empty;
    maximum(totals.backlog,available);
    totals.rx+=aac;
    if(mode==Receiving) maximum(totals.gap,now-payloadAt);
    if(aac) payloadAt=now;
  }
  void woke(uint32_t requested,uint32_t elapsed) {
    if(elapsed>requested) maximum(totals.wake,elapsed-requested);
  }
  Counts take(uint32_t now) {
    account(now);
    Counts copy=totals;
    totals=Counts{};
    return copy;
  }
};

inline uint32_t rate(uint32_t bytes,uint32_t ms) {
  return ms?uint32_t(uint64_t(bytes)*1000/ms):0;
}
struct Window {
  uint32_t span=0,received=0,used=0;
  bool held=false;
};
struct History {
  Window windows[4]{};
  uint32_t pos=0,count=0,end=0,deficit=0,demand=0,duration=0;
  Context key{};
  void invalidate() {
    count=pos=deficit=demand=duration=0;
  }
  void sample(Context current,bool continuous,uint32_t now,uint32_t span,
              const Counts& input,uint32_t consumed) {
    if(!key.same(current)) invalidate();
    key=current;
    end=now;
    if(!continuous || current.mode!=Mode::Play || span<1000 || span>1500 || input.fence) {
      invalidate();
      return;
    }
    auto& slot=windows[pos];
    slot.span=span;slot.received=input.rx;slot.used=consumed;slot.held=input.full!=0;
    pos=(pos+1)%4;
    if(count<4) ++count;
    demand=duration=0;
    uint32_t received=0;
    bool hold=false;
    for(unsigned i=0;i<count;++i) {
      demand+=windows[i].used;
      duration+=windows[i].span;
      received+=windows[i].received;
      hold|=windows[i].held;
    }
    // Require both consecutive two-window blocks to fall short. An
    // isolated empty sampling window during bursty SG delivery is insufficient.
    if(hold || count<4) {deficit=0;return;}
    const auto& a=windows[pos];
    const auto& b=windows[(pos+1)%4];
    const uint32_t olderRx=a.received+b.received,olderUse=a.used+b.used;
    if(olderRx<olderUse && received-olderRx<demand-olderUse) {
      deficit=deficit?deficit+span:duration;
    } else if(!received && deficit && !consumed) {
      deficit+=span; // exhaustion does not cure a previously detected deficit
    } else deficit=0;
  }
  // A paused player spends no AAC. A live but unready transport must not
  // inherit a previous output's rate or take the stopped-player exception.
  bool allows(Context live,uint32_t now,uint32_t fill,uint32_t capacity) const {
    if(live.mode==Mode::Stopped) return true;
    if(live.mode!=Mode::Play || !key.same(live) || !live.session ||
       count!=4 || !demand || now-end>1500 || fill>capacity || deficit) return false;
    for(const auto& w:windows) if(!w.used) return false;
    // Compare without truncating the measured byte rate.
    return uint64_t(fill)*duration>=uint64_t(demand)*10000;
  }
  uint32_t reserve(uint32_t fill) const {
    return count==4 && demand ? uint32_t(uint64_t(fill)*duration/demand) : 0;
  }
};

struct Sample {
  Counts net{};
  uint32_t at=0,span=0,used=0,fill=0,reserveMs=0,deficitMs=0;
  Context key{};
  bool mixed=false;
  template<class Sink> void print(Sink& out,const char* tag,unsigned test,unsigned offset,
                                  const char* stage) const {
    out.printf("[HTTP FLOW] %s id=%u dt=%u tls=%s at=%u sid=%u g=%u mode=%s mix=%u\n",
      tag,test,offset,stage,unsigned(at),unsigned(key.session),unsigned(key.station),name(key.mode),unsigned(mixed));
    out.printf("[HTTP RATE] span_ms=%u rx=%u use=%u fill=%u reserve_ms=%u deficit_ms=%u\n",
      unsigned(span),unsigned(rate(net.rx,span)),unsigned(rate(used,span)),unsigned(fill),
      unsigned(reserveMs),unsigned(deficitMs));
    out.printf("[HTTP POLL] hz=%u n=%u empty=%u wake_ms=%u aac_gap_ms=%u full_ms=%u fence_ms=%u backlog=%u\n",
      unsigned(rate(net.polls,span)),unsigned(net.polls),unsigned(net.empty),unsigned(net.wake),
      unsigned(net.gap),unsigned(net.full),unsigned(net.fence),unsigned(net.backlog));
  }
};

// Loop-owned. Raw consumption counts only bytes actually removed by decoding,
// never the tail jump on a discarded station or session.
struct Monitor {
  History history{};
  Sample latest{},interval{};
  uint32_t origin=0,consumed=0,base=0;
  bool initialized=false,mixed=false;
  Context current{};
  void observe(Context next) {
    if(!current.same(next)) {
      mixed=true;
      history.invalidate();
      current=next;
    }
  }
  bool due(uint32_t now) const {return !initialized || now-origin>=1000;}
  void finish(uint32_t now,uint32_t fill,const Counts& net) {
    const uint32_t span=now-origin,used=consumed-base;
    history.sample(current,initialized && !mixed,now,span,net,used);
    if(!initialized) {initialized=true;latest.at=interval.at=now;latest.key=current;latest.fill=fill;}
    else {
      latest.net=net;latest.at=now;latest.span=span;latest.used=used;
      latest.fill=fill;latest.key=current;latest.mixed=mixed;
      latest.reserveMs=history.reserve(fill);latest.deficitMs=history.deficit;
      if(interval.span && !interval.key.same(current)) interval.mixed=true;
      interval.mixed|=mixed;
      interval.span+=span;interval.used+=used;interval.net.add(net);
      interval.at=now;interval.fill=fill;interval.key=current;
      interval.reserveMs=latest.reserveMs;interval.deficitMs=latest.deficitMs;
    }
    origin=now;base=consumed;mixed=false;
  }
};

// Up to 32 overlapping post-test observation windows. Tag each one with its
// own test ID. Never delay a manual retry for UART capacity.
struct Trace {
  enum Mark { Before, During, Clean, Post5, Post10, Post30 };
  struct Event {
    Sample data{};
    uint32_t id=0,dt=0;
    Mark mark=Before;
    const char* stage=nullptr;
  };
  struct Tail {uint32_t id=0,at=0,next=0;};
  Event events[24]{};
  Tail tails[32]{};
  unsigned head=0,size=0,dropped=0,sequence=0;
  bool active=false;
  uint32_t start=0;
  void push(const Sample& data,unsigned id,unsigned dt,Mark mark,const char* stage) {
    if(size==24) {++dropped;return;}
    Event& e=events[(head+size++)%24];
    e.data=data;e.id=id;e.dt=dt;e.mark=mark;e.stage=stage;
  }
  void begin(const Sample& s,uint32_t now) {
    if(!++sequence) ++sequence;
    start=now;active=true;
    push(s,sequence,0,Before,"before");
  }
  void phase(const Sample& s,uint32_t now,const char* label,bool sampled) {
    if(active && sampled) {
      push(s,sequence,now-start,During,label);
    }
  }
  void complete(const Sample& s,uint32_t now) {
    active=false;
    push(s,sequence,now-start,Clean,"reaped");
    for(auto& t:tails) if(!t.id) {
      t.id=sequence;t.at=now;t.next=0;
      return;
    }
    ++dropped;
  }
  void follow(const Sample& s,uint32_t now) {
    static const uint32_t times[]={5000,10000,30000};
    for(auto& t:tails) if(t.id) {
      while(t.next<3 && now-t.at>=times[t.next]) {
        push(s,t.id,now-t.at,Mark(unsigned(Post5)+t.next),active?"overlap":"post");
        ++t.next;
      }
      if(t.next==3) t.id=0;
    }
  }
  template<class Sink> bool print(Sink& out) {
    if(!size) return false;
    const auto& e=events[head];
    static const char* const tags[]={"before","during","clean","+5","+10","+30"};
    e.data.print(out,tags[unsigned(e.mark)],e.id,e.dt,e.stage);
    head=(head+1)%24;--size;
    return true;
  }
};

// One producer (HTTP) and one consumer (loopTask). Write plain numbers only.
// Indices are published with release/acquire. A full mailbox never blocks RX.
struct Events {
  enum Kind { Station, Open, TcpHost, TcpIP, TcpDone, Singapore, Result,
              BeforeHeap, AfterHeap, CleanupHeap, Recovery };
  struct Item {Kind kind;unsigned a,b,c,d,e;};
  Item items[32]{};
  std::atomic<unsigned> write{0},read{0},lost{0};
  void post(Kind k,unsigned a=0,unsigned b=0,unsigned c=0,unsigned d=0,unsigned e=0) {
    unsigned w=write.load(std::memory_order_relaxed);
    if(w-read.load(std::memory_order_acquire)>=32) {
      lost.store(lost.load(std::memory_order_relaxed)+1,std::memory_order_relaxed);
      return;
    }
    items[w%32]={k,a,b,c,d,e};
    write.store(w+1,std::memory_order_release);
  }
  template<class Sink> bool print(Sink& out) {
    unsigned r=read.load(std::memory_order_relaxed);
    const unsigned end=write.load(std::memory_order_acquire);
    if(r==end)return false;
    for(unsigned n=0;r!=end && n<4;++n,++r) {
      const auto& x=items[r%32];
      switch(x.kind) {
        case Station:out.printf("[STATION] network accepted=%u/%u\n",x.a,x.b);break;
        case Open:out.printf("[NET] attempt=%u station=%u start=%u\n",x.a,x.b,x.c);break;
        case TcpHost:case TcpIP:
          out.printf("[TCP] %s timeout=%u\n",x.kind==TcpHost?"host":"ip",x.a);break;
        case TcpDone:out.printf("[TCP] duration_ms=%u result=%d\n",x.a,int(x.b));break;
        case Singapore:
          out.printf("[SG TEXT] mode=%s interval=%u http=%u station=%u gen=%u\n",
            !x.a?"invalid":x.a==1?"legacy":"positioned",x.b,x.c,x.d,x.e);break;
        case Result:
          out.printf("[NET] attempt=%u duration_ms=%u result=%u stack_free=%u\n",x.a,x.b,x.c,x.d);
          out.printf("[NET] open=%u\n",x.c);break;
        case Recovery:out.printf("[NET RECOVERY] dead=%u idle=%u fill=%u sid=%u at=%u\n",
                                   x.a,x.b,x.c,x.d,x.e);break;
        default:
          out.printf("[%s] internal free=%u int_min=%u largest=%u PSRAM free=%u largest=%u\n",
            x.kind==BeforeHeap?"before HTTP open":x.kind==AfterHeap?"after HTTP open":"after HTTP cleanup",
            x.a,x.b,x.c,x.d,x.e);break;
      }
    }
    read.store(r,std::memory_order_release);
    return true;
  }
};

struct Diagnostics {
  Monitor monitor;
  Trace trace;
  Events events;
};
} // namespace httpRx
