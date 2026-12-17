#pragma once
#include <stdint.h>
#include <string.h>
#include "PageWindow.h"

namespace radioBt {
// The decoder owns all measurements. Positions are monotonic ring counters.
// A page can always proceed without withholding HTTP reads.
struct PageReserve {
  unsigned session=0,revision=0,at=0,head=0,tail=0,previous=0,rate=0;
  unsigned floor=0,budget=0,baseline=0,releaseAt=0,recoveredMs=0,releaseHead=0;
  unsigned firstMs=0,low=0,healthy=0;
  unsigned proposed=0,reference=0,anchor=0,debt=0,priorFill=0,olderFill=0,slackMs=0;
  bool expired=false,stable=false;
  const char* decision="inactive";
  bool delivering=false,sampling=false,armed=false,recovering=false,first=false,settled=false;
  enum : unsigned { window=1000, reserveMs=3000, maxGap=1500, observeMs=8000 };
  void reset(){*this=PageReserve{};}
  void beginSample(unsigned now,unsigned written,unsigned consumed){
    at=now;head=written;tail=consumed;
  }
  void sample(unsigned now,unsigned id,unsigned rev,bool active,unsigned written,unsigned consumed){
    const unsigned fill=written-consumed;
    if(!active || fill>262144 || id!=session || rev!=revision){
      if(sampling)reset();
      if(!active || fill>262144)return;
    }
    if(!sampling){
      sampling=true;session=id;revision=rev;
      beginSample(now,written,consumed);return;
    }
    // Expiry only ends the pending veto. Keep measuring actual receipt,
    // low water and deficits. Never manufacture a completed refill.
    if(recovering && now-releaseAt>=observeMs){recovering=false;expired=true;}
    if(recovering || expired){
      if(fill<low)low=fill;
      if(!first && written!=releaseHead){first=true;firstMs=now-releaseAt;}
    }
    const unsigned dt=now-at;
    if(dt<window)return;
    const unsigned used=consumed-tail,received=written-head;
    beginSample(now,written,consumed);
    if(dt>maxGap || !used || used>262144){
      rate=previous=healthy=0;stable=false;return;
    }
    const unsigned recent=(used*1000u+dt-1)/dt;
    rate=previous?(recent>previous?recent:previous):0;
    previous=recent;
    delivering=uint64_t(received)*100>=uint64_t(used)*95;
    if((recovering || expired) && first){
      healthy=delivering?(healthy<2?healthy+1:2):0;
      // Allow a single 1024-byte receive quantum of sampling skew.
      stable=healthy>=2 && fill+1024>=olderFill;
      olderFill=priorFill;priorFill=fill;
      if(healthy>=2 && fill>=baseline){
        recoveredMs=now-releaseAt;recovering=expired=false;settled=true;
        if(fill>=anchor)anchor=0;
      }
    }
  }
  static bool hold(unsigned elapsed,unsigned cap,unsigned fill,unsigned stopAt){
    return PageWindow::safe(fill) && fill>stopAt && elapsed<cap && cap-elapsed>=5;
  }
  unsigned reject(const char* why){
    decision=why;budget=0;return 0;
  }
  // A network release with no withheld read creates no new refill debt.
  void cancelUnused(){armed=false;}
  unsigned plan(unsigned now,unsigned fill,unsigned latency=0,const char* blocked=nullptr){
    budget=floor=debt=slackMs=0;
    if(blocked)return reject(blocked);
    if(armed)return reject("already_paused");
    if(fill>262144)return reject("invalid_fill");
    if(!rate || now-at>maxGap)return reject("rate_unavailable");
    // Three seconds at 125% of the faster window plus one receive block.
    // Stop earlier for the measured poll/read/wake cost and a scheduler
    // allowance. Arithmetic is bounded by the ring and sample duration.
    const unsigned padded=rate+(rate+3)/4;
    floor=padded*(reserveMs/1000)+1024;
    if(floor<PageWindow::Floor)floor=PageWindow::Floor;
    if(latency>PageWindow::Limit)return reject("worker_latency");
    slackMs=latency<295?300:latency+5;
    floor+=unsigned((uint64_t(padded)*slackMs+999)/1000);
    if(recovering)return reject("refill_pending");
    if(!delivering)return reject("delivery_deficit");
    if(expired && (!first || !stable || (fill+4096<baseline && fill<low+1024)))
      return reject("refill_unstable");
    // A paced stream can settle below a transient peak. On the first
    // measured plateau cap that peak's charge to four HTTP blocks. Keep
    // this reference across later partial refills, never ratchet it down.
    reference=anchor;
    if(expired && !reference)reference=baseline<fill+4096?baseline:fill+4096;
    debt=reference>fill?reference-fill:0;
    if(fill<=floor)return reject("low_reserve");
    floor+=debt;
    if(fill<=floor)return reject("refill_debt");
    budget=(fill-floor)*1000u/padded;
    if(budget<100)return reject("short_budget");
    if(budget>PageWindow::Limit)budget=PageWindow::Limit;
    decision=expired?"stable_partial":"reserve_ok";
    proposed=fill;armed=true;
    return budget;
  }
  void resume(unsigned now,unsigned written,unsigned consumed){
    if(!armed)return;
    armed=false;recovering=true;settled=first=expired=stable=false;
    baseline=proposed;anchor=reference;
    priorFill=olderFill=written-consumed;
    releaseAt=now;releaseHead=written;low=written-consumed; // conservative first post-release sample
    healthy=firstMs=recoveredMs=0;
    beginSample(now,written,consumed);
  }
};

// Wired, one-shot A/B control. Only a new local GTA station selection
// consumes the request. No NVS writes and no echo of incoming characters.
struct LanTrial {
  char line[13]{};
  unsigned length=0;
  int accept(char c){
    if(c=='\r' || c=='\n'){
      const bool prefix=!memcmp(line,"WG046 ",6) || !memcmp(line,"WG045 ",6) || !memcmp(line,"WG044 ",6);
      const int result=prefix && length==12 && !memcmp(line+6,"LAN100",6)?100:
                       prefix && length==11 && !memcmp(line+6,"LAN32",5)?32:0;
      length=0;memset(line,0,sizeof(line));return result;
    }
    if(length<sizeof(line))line[length++]=c;
    return 0;
  }
  static bool eligible(bool remote,bool internet,bool selected){
    return selected && !remote && !internet;
  }
};

// Profile close and HCI teardown arrive through different dispatchers.
// Fence another outgoing procedure until the handle is closed. A missing
// GAP event cannot wedge the manager indefinitely.
struct AclFence {
  bool pending=false;
  unsigned since=0;
  bool wait(unsigned now,bool ended,bool hadHandle,bool released){
    if(released)pending=false;
    else if(ended && hadHandle && !pending){pending=true;since=now;}
    if(pending && now-since>=PageWindow::Limit)pending=false;
    return pending;
  }
};
}
