#pragma once
#include <stdint.h>
#include <atomic>
#include "PageReserve.h"

namespace radioBt {
// Gate edges are serialized by the adapter in main.cpp. No operation waits
// for another task to run. Ticket zero is reserved for "no request".
struct PageGate {
  enum : unsigned { AckLimit=40, Lead=60, Limit=100 };
  unsigned serial=0,requested=0,ackAt=0,stopped=0,head=0,tail=0,attempt=0,rate=0;
  bool open=false,acked=false;
  unsigned begin(unsigned now,unsigned bps){
    if(!++serial)++serial;
    requested=now;rate=bps;attempt=0;open=true;acked=false;
    return serial;
  }
  bool acknowledge(unsigned id,unsigned now,unsigned written){
    if(!open || id!=serial)return false;
    if(!acked){
      if(now-requested>AckLimit)return false;
      ackAt=now;head=written;acked=true;
    }
    return attempt || now-requested<Limit;
  }
  bool stop(unsigned id,unsigned now,unsigned consumed){
    if(!open || id!=serial)return false;
    open=false;stopped=now;tail=consumed;
    return true;
  }
  enum class Step { Wait, Quiet, Live };
  Step inspect(unsigned now,unsigned cap,unsigned fill,unsigned floor) const {
    const unsigned elapsed=now-requested;
    if(!open || elapsed>Limit || !PageReserve::hold(elapsed,cap,fill,floor))return Step::Live;
    if(!acked)return elapsed<AckLimit?Step::Wait:Step::Live;
    // Keep at least half of a short budget for the actual page.
    const unsigned lead=cap<240?cap/4:unsigned(Lead);
    if(now-ackAt<lead && elapsed<Limit && elapsed<cap/2)return Step::Wait;
    return Step::Quiet;
  }
  bool commit(unsigned id,unsigned now,unsigned cap,unsigned fill,unsigned floor,unsigned n){
    if(attempt || !n || id!=serial || inspect(now,cap,fill,floor)!=Step::Quiet)return false;
    attempt=n;return true;
  }
};

// One fixed deadline, measured from the original retry due time. Evaluate
// the normal admission policy on a copy with only the pending veto expired.
struct RetryOpportunity {
  unsigned waited=0;
  bool pending=false;
  void reset(){pending=false;waited=0;}
  bool defer(const PageReserve& reserve,unsigned now,unsigned due,unsigned fill,
             unsigned latency,const char* blocked){
    if(pending)waited=now-due;
    if(blocked || !reserve.recovering || reserve.armed || now-due>=1200 ||
       now-reserve.releaseAt>=PageReserve::observeMs ||
       reserve.releaseAt+PageReserve::observeMs-due>1200)return false;
    PageReserve trial=reserve;
    trial.recovering=false;trial.expired=true;
    if(!trial.plan(now,fill,latency))return false;
    pending=true;return true;
  }
};

// Counters describe requests that reached the connection API. Only media
// STARTED is success. Do not turn a subsequent switch into a failed dial.
struct PageCounts {
  unsigned dials[2]{},started[2]{},cancelled[2]{};
  unsigned began=0,kind=0,index=0;
  bool open=false,sequenceActive=false;
  unsigned completed(unsigned k) const {
    return dials[k]-cancelled[k]-unsigned(open && kind==k);
  }
  void dial(unsigned now,bool retry){
    // After an established link drops, automatic policy schedules its
    // first reconnect with backoff. That is a new sequence.
    retry=retry && sequenceActive;
    if(!retry){began=now;index=0;}
    ++index;sequenceActive=true;
    kind=retry?1:0;++dials[kind];open=true;
  }
  bool finish(bool success,bool cancel){
    if(!open)return false;
    open=false;
    if(success || cancel)sequenceActive=false;
    if(success)++started[kind];
    else if(cancel)++cancelled[kind];
    return true;
  }
};

struct Delivery {
  unsigned n=0,session=0,delay=0,peakIdle=0,low=0,backlog=0;
  unsigned rx250=0,rx500=0,rx1000=0;
  int first=-1,recovery=-1;
  bool tunnel=false;
};

// HTTP is the sole producer. A completed observation is copied to a single
// slot for the decoder's deferred UART producer. Never inspect another
// task's live socket, or retain a slice across a stream change.
struct DeliveryWatch {
  Delivery sample,posted;
  std::atomic<bool> ready{false};
  unsigned ticket=0,revision=0,released=0,rate=0,last=0,bin=0,bytes=0;
  bool measuring=false,good=false;
  void cancel(){ticket=0;measuring=false;}
  void hold(unsigned id,unsigned rev){ticket=id;revision=rev;measuring=false;}
  void resume(const PageGate& gate,unsigned now,unsigned session,unsigned rev,bool remote){
    const bool valid=ticket && ticket==gate.serial && !gate.open && gate.acked &&
                     gate.attempt && revision==rev;
    cancel();
    if(!valid)return;
    sample=Delivery{};
    sample.n=gate.attempt;sample.session=session;sample.tunnel=remote;
    sample.delay=now-gate.stopped;sample.low=gate.head-gate.tail;
    released=gate.stopped;rate=gate.rate;last=bin=bytes=0;
    measuring=true;good=false;
  }
  void observe(unsigned now,unsigned session,unsigned rev,unsigned before,
               unsigned payload,unsigned staged){
    if(!measuring)return;
    if(session!=sample.session || revision!=rev){cancel();return;}
    const unsigned elapsed=now-released;
    const unsigned t=elapsed>2000?2000:elapsed;
    if(t-last>sample.peakIdle)sample.peakIdle=t-last;
    // Four fixed half-second bins. Late polls cannot assign a burst to
    // an earlier bin. Two consecutive bins at 95% confirm delivery.
    while(bin<4 && t>=(bin+1)*500){
      const bool enough=rate && uint64_t(bytes)*200>=uint64_t(rate)*95;
      ++bin;
      if(good && enough && sample.recovery<0)sample.recovery=int(bin*500);
      good=enough;bytes=0;
    }
    if(elapsed<2000){
      if(before<sample.low)sample.low=before;
      if(staged>sample.backlog)sample.backlog=staged;
      if(!payload)return;
      if(sample.first<0)sample.first=int(t);
      last=t;bytes+=payload;
      if(t<250)sample.rx250+=payload;
      if(t<500)sample.rx500+=payload;
      if(t<1000)sample.rx1000+=payload;
      return;
    }
    measuring=false;
    if(!ready.load(std::memory_order_acquire)){
      posted=sample;
      ready.store(true,std::memory_order_release);
    }
  }
};
}
