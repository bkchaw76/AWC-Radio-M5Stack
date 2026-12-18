#pragma once
#include "BtMenu.h"

namespace radioBt {
// One outbound BR/EDR peer. Only public status codes, never packet contents,
// passkeys, PINs or link keys. Both arrays live in Runtime (PSRAM).
struct LinkTrace {
  struct Row {
    const char* event;
    uint32_t ms;
    int32_t code;
  };
  static constexpr unsigned capacity=56;
  Address peer;
  unsigned attempt=0,start=0,count=0;
  uint16_t handle=0xffff;
  void *signal=nullptr,*media=nullptr,*stream=nullptr;
  bool overflow=false,down=false,open=false;
  Row rows[capacity]{};
  bool matches(const uint8_t* id) const {return attempt && id && peer==address(id);}
  bool link(uint16_t id) const {return !down && attempt && id!=0xffff && id==handle;}
  void add(unsigned now,const char* what,int code=-1){
    if(!attempt)return;
    // Retain initial setup evidence and the most recent terminal events.
    if(count==capacity){
      overflow=true;
      for(unsigned i=capacity-7;i<capacity;++i)rows[i-1]=rows[i];
      --count;
    }
    rows[count++]={what,now-start,code};
  }
  void begin(Address id,unsigned n,unsigned now,bool dedicated,int bond){
    peer=id;attempt=n;start=now;count=0;handle=0xffff;
    signal=media=stream=nullptr;overflow=down=open=false;
    add(now,dedicated?"Pair only":"Audio dial");
    add(now,bond<0?"Bond unknown":bond?"Saved key":"No saved key");
  }
  void channel(unsigned now,void* ccb,bool ours){
    if(!ccb)return;
    if(signal==ccb)signal=nullptr;
    if(media==ccb)media=nullptr;
    if(!ours || down)return;
    if(open)media=ccb;
    else signal=ccb;
    add(now,open?"Media security":"Signal security");
  }
  void response(unsigned now,void* ccb,unsigned event,const void* data){
    if(!ccb || (ccb!=signal && ccb!=media) || down)return;
    switch(event){
      case 7:add(now,"L2 sec clear");break;
      case 8:add(now,"Security failed");break;
      case 11:case 12:case 13:{
        if(!data)return;
        // IDF 4.4.7 l2c_main.c hands us tL2C_CONN_INFO only on these events.
        uint16_t result,status;
        memcpy(&result,static_cast<const uint8_t*>(data)+10,2);
        memcpy(&status,static_cast<const uint8_t*>(data)+12,2);
        add(now,event==11?"L2 accepted":event==12?"L2 pending":
          result==2?"L2 bad PSM":result==3?"L2 security":result==4?"L2 no space":"L2 rejected",result);
        if(status || event==12)add(now,"L2 status",status);
        if(event==13)channel(now,ccb,false);
        break;
      }
      case 16:add(now,"L2 cfg reject");break;
      case 17:add(now,"Peer L2 close");channel(now,ccb,false);break;
      case 27:add(now,"Local L2 close");break;
      case 32:add(now,"L2 timeout");break;
    }
  }
  static const char* profile(unsigned code){
    switch(code){
      case 0:return "A2DP opened";
      case 2:return "SDP failed";
      case 3:return "Stream fail";
      case 4:return "No resources";
      case 5:return "Role failure";
      case 6:return "No endpoint";
      default:return "A2DP failed";
    }
  }
  void draw(Screen& s,unsigned page) const {
    s.selected=7;
    const unsigned pages=count?(count+6)/7:1;
    page%=pages;
    snprintf(s.heading,sizeof(s.heading),"BT #%u  ms   %u/%u%s",attempt,page+1,pages,overflow?" +":"");
    for(unsigned i=0;i<7;++i){
      auto& line=s.rows[i];
      line.label[0]=line.value[0]=0;
      const unsigned index=7*page+i;
      if(index>=count)continue;
      const auto& row=rows[index];
      copyText(line.label,sizeof(line.label),row.event);
      if(row.code<0)snprintf(line.value,sizeof(line.value),"%u",unsigned(row.ms));
      else snprintf(line.value,sizeof(line.value),"%u  %02X",unsigned(row.ms),unsigned(row.code));
    }
    if(!count)copyText(s.rows[0].label,64,"No trace this boot");
  }
};
} // namespace radioBt
