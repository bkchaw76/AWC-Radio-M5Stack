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
  bool delivering=false,sampling=false,armed=false,recovering=false,first=false,settled=false;
  enum : unsigned { window=1000, reserveMs=3000, maxGap=1500 };
  void reset(){*this=PageReserve{};}
  void beginSample(unsigned now,unsigned written,unsigned consumed){
    at=now;head=written;tail=consumed;
  }
  void sample(unsigned now,unsigned id,unsigned rev,bool active,unsigned written,unsigned consumed){
    const unsigned fill=written-consumed;
    if(!active || fill>262144 || id!=session || rev!=revision){
      reset();
      if(!active || fill>262144)return;
    }
    if(!sampling){
      sampling=true;session=id;revision=rev;
      beginSample(now,written,consumed);return;
    }
    if(recovering){
      if(fill<low)low=fill;
      if(!first && written!=releaseHead){first=true;firstMs=now-releaseAt;}
    }
    const unsigned dt=now-at;
    if(dt<window)return;
    const unsigned used=consumed-tail,received=written-head;
    beginSample(now,written,consumed);
    if(dt>maxGap || !used || used>262144){
      rate=previous=healthy=0;return;
    }
    const unsigned recent=(used*1000u+dt-1)/dt;
    rate=previous?(recent>previous?recent:previous):0;
    previous=recent;
    delivering=uint64_t(received)*100>=uint64_t(used)*95;
    // Re-arm only after two complete healthy windows and actual refill.
    if(recovering && first){
      healthy=delivering?healthy+1:0;
      if(healthy>=2 && fill>=baseline){
        recoveredMs=now-releaseAt;recovering=false;settled=true;
      }
    }
  }
  unsigned plan(unsigned now,unsigned fill){
    budget=floor=0;
    if(!rate || !delivering || now-at>maxGap || recovering || armed || !PageWindow::safe(fill))return 0;
    // Charge a 25% variable-rate margin. Preserve at least three seconds
    // of that padded rate, plus one maximum HTTP receive quantum.
    const unsigned padded=rate+(rate+3)/4;
    floor=padded*(reserveMs/1000)+1024;
    if(floor<PageWindow::Floor)floor=PageWindow::Floor;
    if(fill<=floor)return 0;
    budget=(fill-floor)*1000u/padded;
    if(budget<100){budget=0;return 0;}
    if(budget>PageWindow::Limit)budget=PageWindow::Limit;
    armed=true;baseline=fill;
    return budget;
  }
  void resume(unsigned now,unsigned written,unsigned consumed){
    if(!armed)return;
    armed=false;recovering=true;settled=first=false;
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
      const int result=length==12 && !memcmp(line,"WG044 LAN100",12)?100:
                       length==11 && !memcmp(line,"WG044 LAN32",11)?32:0;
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
