#pragma once
// Included after the BTC signal lock and runtime in BtManager.h.
// IDF 4.4.7 btc_dm_sp_cfm_req_evt skips GAP entirely for Just Works.
// Intercept positive confirmations only. A UI-approved confirmation
// comes back through btc_gap_bt_ssp_confirm and consumes one grant.
// Never call Bluedroid while holding the signal lock.
extern "C" void __real_BTA_DmConfirm(uint8_t*,bool);
extern "C" void __wrap_BTA_DmConfirm(uint8_t* addr,bool accept){
  using namespace radioBt;
  bool defer=false;
  if(accept){
    const auto id=address(addr);
    const unsigned now=millis();
    portENTER_CRITICAL(&radioBt::lock);
    const bool ours=id.valid() && id==sig.expected && !sig.closing && !pairingGate.closed;
    accept=ours && pairingGate.consume(now);
    if(ours && !accept && pairingGate.observed==Method::None)
      defer=pairingGate.ask(id,Method::Consent,0,now);
    if(defer)rt->trace.add(now,"SSP consent");
    else if(ours)rt->trace.add(now,accept?"SSP accepted":"SSP declined");
    portEXIT_CRITICAL(&radioBt::lock);
  }
  if(!defer)__real_BTA_DmConfirm(addr,accept);
}

// Observe the existing A2DP Audio Sink SDP operation. IDF 4.4.7
// serializes searches on BTU. The database and service are opaque,
// borrowed pointers. No second discovery or result ownership.
using AwcSdpDone=void(*)(bool,void*);
extern "C" uint8_t __real_A2D_FindService(uint16_t,uint8_t*,void*,AwcSdpDone);
namespace radioBt {
static AwcSdpDone originalSdp=nullptr;
static unsigned sdpAttempt=0;
static void onSdp(bool found,void* service){
  const auto cb=originalSdp;
  originalSdp=nullptr;
  portENTER_CRITICAL(&lock);
  if(sdpAttempt==pairingGate.attempt){
    pairingGate.search=found?Search::Found:Search::Failed;
    rt->trace.add(millis(),found?"SDP sink OK":"SDP no sink");
  }
  portEXIT_CRITICAL(&lock);
  cb(found,service);
}
static bool challenge(const uint8_t* bda,Method method,unsigned value=0){
  const Address id=address(bda);
  const unsigned now=millis();
  portENTER_CRITICAL(&lock);
  const bool ok=sig.expected==id && !sig.closing && pairingGate.ask(id,method,value,now);
  if(sig.expected==id)rt->trace.add(now,ok?methodName(method):"Prompt blocked");
  portEXIT_CRITICAL(&lock);
  return ok;
}
}
extern "C" uint8_t __wrap_A2D_FindService(uint16_t uuid,uint8_t* addr,void* db,AwcSdpDone cb){
  using namespace radioBt;
  if(uuid!=0x110b || !cb || originalSdp)return __real_A2D_FindService(uuid,addr,db,cb);
  portENTER_CRITICAL(&radioBt::lock);
  sdpAttempt=sig.expected==address(addr) && !sig.closing?pairingGate.attempt:0;
  if(sdpAttempt)pairingGate.search=Search::Looking;
  portEXIT_CRITICAL(&radioBt::lock);
  if(!sdpAttempt)return __real_A2D_FindService(uuid,addr,db,cb);
  originalSdp=cb;
  const auto status=__real_A2D_FindService(uuid,addr,db,onSdp);
  if(status){
    originalSdp=nullptr;
    portENTER_CRITICAL(&radioBt::lock);
    if(sdpAttempt==pairingGate.attempt)pairingGate.search=Search::Busy;
    portEXIT_CRITICAL(&radioBt::lock);
  }
  return status;
}
