#pragma once
// Pinned ESP-IDF v4.4.7, classic Bluedroid. All observers forward the
// unmodified call outside the lock. No UI, I/O, heap, keys or PIN storage.
extern "C" void BTA_DmBondByTransport(uint8_t*,uint8_t);
extern "C" void BTA_DmBondCancel(uint8_t*);
extern "C" bool BTM_GetSecurityFlags(uint8_t*,uint8_t*);

namespace radioBt {
template<class F> static inline void observeBt(F f){
  if(!rt)return;
  portENTER_CRITICAL(&lock);
  f(rt->trace);
  portEXIT_CRITICAL(&lock);
}
static void tracePeer(const uint8_t* peer,const char* name,int code=-1){
  observeBt([&](LinkTrace& t){if(t.matches(peer))t.add(millis(),name,code);});
}
static void traceHandle(uint16_t handle,const char* name,int code=-1){
  observeBt([&](LinkTrace& t){if(t.link(handle))t.add(millis(),name,code);});
}
static Address fromHci(const uint8_t* wire){
  Address id;
  for(unsigned i=0;i<6;++i)id.bytes[i]=wire[5-i];
  return id;
}
using AvCallback=void(*)(uint8_t,void*);
static AvCallback avClient=nullptr;
static void avEvent(uint8_t event,void* data){
  // BTA_AV_OPEN_EVT. btc_av discards the original status on failure.
  if(event==2 && data){
    auto* opened=static_cast<const uint8_t*>(data);
    tracePeer(opened+2,LinkTrace::profile(opened[8]),opened[8]);
  }
  avClient(event,data);
}
}
extern "C" void __real_BTA_AvEnable(uint16_t,uint16_t,radioBt::AvCallback);
extern "C" void __wrap_BTA_AvEnable(uint16_t sec,uint16_t feat,radioBt::AvCallback cb){
  radioBt::avClient=cb;
  __real_BTA_AvEnable(sec,feat,cb?radioBt::avEvent:nullptr);
}

extern "C" void __real_btm_sec_connected(uint8_t*,uint16_t,uint8_t,uint8_t);
extern "C" void __wrap_btm_sec_connected(uint8_t* id,uint16_t h,uint8_t status,uint8_t enc){
  radioBt::observeBt([&](radioBt::LinkTrace& t){
    if(!t.matches(id))return;
    t.add(millis(),"ACL status",status);
    if(!status){
      t.handle=h;t.down=false;
      t.add(millis(),"ACL encryption",enc);
    }
  });
  __real_btm_sec_connected(id,h,status,enc);
}
extern "C" bool __real_btsnd_hcic_auth_request(uint16_t);
extern "C" bool __wrap_btsnd_hcic_auth_request(uint16_t h){
  const bool sent=__real_btsnd_hcic_auth_request(h);
  radioBt::traceHandle(h,sent?"Auth request":"Auth send fail");
  return sent;
}
extern "C" void __real_btm_sec_link_key_request(uint8_t*);
extern "C" void __wrap_btm_sec_link_key_request(uint8_t* id){
  uint8_t flags=0;
  const bool known=BTM_GetSecurityFlags(id,&flags);
  radioBt::tracePeer(id,!known?"Key unknown":(flags&0x10)?"Key available":"Key missing");
  __real_btm_sec_link_key_request(id);
}
extern "C" void __real_btm_sec_auth_complete(uint16_t,uint8_t);
extern "C" void __wrap_btm_sec_auth_complete(uint16_t h,uint8_t status){
  radioBt::traceHandle(h,"HCI auth done",status);
  __real_btm_sec_auth_complete(h,status);
}
extern "C" void __real_btm_sec_encrypt_change(uint16_t,uint8_t,uint8_t);
extern "C" void __wrap_btm_sec_encrypt_change(uint16_t h,uint8_t status,uint8_t on){
  radioBt::traceHandle(h,status?"Encrypt failed":on?"Encryption on":"Encryption off",status);
  __real_btm_sec_encrypt_change(h,status,on);
}
extern "C" void __real_btm_io_capabilities_rsp(uint8_t*);
extern "C" void __wrap_btm_io_capabilities_rsp(uint8_t* p){
  const auto peer=radioBt::fromHci(p);
  radioBt::tracePeer(peer.bytes,"Peer IO",p[6]);
  radioBt::tracePeer(peer.bytes,"Peer AuthReq",p[8]);
  __real_btm_io_capabilities_rsp(p);
}
extern "C" bool __real_btsnd_hcic_io_cap_req_reply(uint8_t*,uint8_t,uint8_t,uint8_t);
extern "C" bool __wrap_btsnd_hcic_io_cap_req_reply(uint8_t* id,uint8_t io,uint8_t oob,uint8_t req){
  radioBt::tracePeer(id,"Local IO",io);
  radioBt::tracePeer(id,"Local AuthReq",req);
  return __real_btsnd_hcic_io_cap_req_reply(id,io,oob,req);
}
extern "C" void __real_btm_simple_pair_complete(uint8_t*);
extern "C" void __wrap_btm_simple_pair_complete(uint8_t* p){
  radioBt::tracePeer(radioBt::fromHci(p+1).bytes,"HCI SSP done",p[0]);
  __real_btm_simple_pair_complete(p);
}
extern "C" bool __real_btsnd_hcic_disconnect(uint16_t,uint8_t);
extern "C" bool __wrap_btsnd_hcic_disconnect(uint16_t h,uint8_t reason){
  const bool sent=__real_btsnd_hcic_disconnect(h,reason);
  radioBt::traceHandle(h,sent?"Local HCI close":"Close send fail",reason);
  return sent;
}
extern "C" void __real_btm_acl_disconnected(uint16_t,uint8_t);
extern "C" void __wrap_btm_acl_disconnected(uint16_t h,uint8_t reason){
  radioBt::observeBt([&](radioBt::LinkTrace& t){
    if(!t.link(h))return;
    t.add(millis(),reason==0x13?"Remote ended":reason==0x16?"Local ended":"ACL ended",reason);
    t.down=true;t.media=t.signal=t.stream=nullptr;
  });
  __real_btm_acl_disconnected(h,reason);
}

using AwcSecCallback=void(*)(uint8_t*,uint8_t,void*,uint8_t);
extern "C" uint8_t __real_btm_sec_l2cap_access_req(uint8_t*,uint16_t,uint16_t,bool,AwcSecCallback,void*);
extern "C" uint8_t __wrap_btm_sec_l2cap_access_req(uint8_t* addr,uint16_t psm,uint16_t h,bool out,
                                                 AwcSecCallback cb,void* ccb){
  uint8_t flags=0;
  const bool known=psm==0x19 && BTM_GetSecurityFlags(addr,&flags);
  radioBt::observeBt([&](radioBt::LinkTrace& t){
    const bool ours=psm==0x19 && t.matches(addr) && t.link(h);
    t.channel(millis(),ccb,ours);
    if(ours && known)t.add(millis(),"Security flags",flags & 0x36);
  });
  return __real_btm_sec_l2cap_access_req(addr,psm,h,out,cb,ccb);
}
// After a positive L2CAP reply avdt_l2c.c requests a second, channel-specific
// security check. Report entry and immediate return, not asynchronous success.
extern "C" uint8_t __real_btm_sec_mx_access_request(uint8_t*,uint16_t,bool,uint32_t,uint32_t,AwcSecCallback,void*);
extern "C" uint8_t __wrap_btm_sec_mx_access_request(uint8_t* addr,uint16_t psm,bool out,uint32_t proto,
                                                   uint32_t chan,AwcSecCallback cb,void* ref){
  if(psm==0x19)radioBt::tracePeer(addr,"AV security");
  const auto result=__real_btm_sec_mx_access_request(addr,psm,out,proto,chan,cb,ref);
  if(psm==0x19)radioBt::tracePeer(addr,"AV sec return",result);
  return result;
}
extern "C" void __real_l2c_csm_execute(void*,uint16_t,void*);
extern "C" void __wrap_l2c_csm_execute(void* ccb,uint16_t event,void* data){
  // L2CAP data (20/30) bypasses tracing entirely.
  if(event==7 || event==8 || (event>=11 && event<=13) || event==16 ||
     event==17 || event==27 || event==32)
    radioBt::observeBt([&](radioBt::LinkTrace& t){t.response(millis(),ccb,event,data);});
  __real_l2c_csm_execute(ccb,event,data);
}

// AVDT CCB starts with peer_addr. Bind SCB responses to our SETCONFIG.
extern "C" void __real_avdt_msg_send_cmd(void*,void*,uint8_t,void*);
extern "C" void __wrap_avdt_msg_send_cmd(void* c,void* s,uint8_t id,void* params){
  radioBt::observeBt([&](radioBt::LinkTrace& t){
    if(!t.matches(static_cast<const uint8_t*>(c)) || t.down)return;
    if(id==3)t.stream=s;
    t.add(millis(),id==1?"Discover req":id==2 || id==12?"Caps req":id==3?"Config req":
                  id==6?"Open req":id==7?"Start req":id==8?"Close req":"AVDTP cmd",id);
  });
  __real_avdt_msg_send_cmd(c,s,id,params);
}
extern "C" void __real_avdt_ccb_ll_opened(void*,void*);
extern "C" void __wrap_avdt_ccb_ll_opened(void* cb,void* data){
  radioBt::observeBt([&](radioBt::LinkTrace& t){
    if(t.down || !t.matches(static_cast<const uint8_t*>(cb)))return;
    t.open=true;
    t.add(millis(),"Signal open");
  });
  __real_avdt_ccb_ll_opened(cb,data);
}
extern "C" void __real_avdt_ccb_hdl_discover_rsp(void*,void*);
extern "C" void __wrap_avdt_ccb_hdl_discover_rsp(void* cb,void* data){
  radioBt::observeBt([&](radioBt::LinkTrace& t){
    if(t.down || !t.matches(static_cast<const uint8_t*>(cb)))return;
    t.add(millis(),"Discover rsp",data?*static_cast<const uint8_t*>(data):-1);
  });
  __real_avdt_ccb_hdl_discover_rsp(cb,data);
}
extern "C" void __real_avdt_ccb_hdl_getcap_rsp(void*,void*);
extern "C" void __wrap_avdt_ccb_hdl_getcap_rsp(void* cb,void* data){
  radioBt::observeBt([&](radioBt::LinkTrace& t){
    if(t.down || !t.matches(static_cast<const uint8_t*>(cb)))return;
    t.add(millis(),"Caps rsp",data?*static_cast<const uint8_t*>(data):-1);
  });
  __real_avdt_ccb_hdl_getcap_rsp(cb,data);
}
extern "C" void __real_avdt_scb_hdl_setconfig_rsp(void*,void*);
extern "C" void __wrap_avdt_scb_hdl_setconfig_rsp(void* cb,void* data){
  radioBt::observeBt([&](radioBt::LinkTrace& t){
    if(t.down || !cb || t.stream!=cb)return;
    t.add(millis(),"Config OK");
  });
  __real_avdt_scb_hdl_setconfig_rsp(cb,data);
}
extern "C" void __real_avdt_scb_hdl_setconfig_rej(void*,void*);
extern "C" void __wrap_avdt_scb_hdl_setconfig_rej(void* cb,void* data){
  radioBt::observeBt([&](radioBt::LinkTrace& t){
    if(t.down || !cb || t.stream!=cb)return;
    t.add(millis(),"Config reject",data?*static_cast<const uint8_t*>(data):-1);
  });
  __real_avdt_scb_hdl_setconfig_rej(cb,data);
}
extern "C" void __real_avdt_scb_hdl_open_rsp(void*,void*);
extern "C" void __wrap_avdt_scb_hdl_open_rsp(void* cb,void* data){
  radioBt::observeBt([&](radioBt::LinkTrace& t){
    if(t.down || !cb || t.stream!=cb)return;
    t.add(millis(),"Open OK");
  });
  __real_avdt_scb_hdl_open_rsp(cb,data);
}
extern "C" void __real_avdt_scb_hdl_open_rej(void*,void*);
extern "C" void __wrap_avdt_scb_hdl_open_rej(void* cb,void* data){
  radioBt::observeBt([&](radioBt::LinkTrace& t){
    if(t.down || !cb || t.stream!=cb)return;
    t.add(millis(),"Open reject",data?*static_cast<const uint8_t*>(data):-1);
  });
  __real_avdt_scb_hdl_open_rej(cb,data);
}
extern "C" void __real_avdt_scb_hdl_tc_open(void*,void*);
extern "C" void __wrap_avdt_scb_hdl_tc_open(void* cb,void* data){
  radioBt::observeBt([&](radioBt::LinkTrace& t){
    if(t.down || !cb || t.stream!=cb)return;
    t.add(millis(),"Transport up");
  });
  __real_avdt_scb_hdl_tc_open(cb,data);
}
