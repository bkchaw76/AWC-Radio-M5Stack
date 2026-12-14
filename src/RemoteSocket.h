#pragma once
#include "RemoteAccess.h"
#include "RemotePolicy.h"
#include <Arduino.h>
#include <esp_random.h>
#include <lwip/dns.h>
#include <lwip/tcpip.h>
#include <lwip/sockets.h>
#include <fcntl.h>
#include <unistd.h>
#include <errno.h>

namespace remote {
// The DNS callback may outlive cancellation. Its only target is this one
// permanent slot, containing no task pointer, socket, credential or heap data.
// No new lookup can reuse it until the preceding callback has published.
struct Resolver {
  std::atomic<bool> busy{false};
  const char* name=nullptr;
  uint32_t address=0;
  static void done(const char*,const ip_addr_t* ip,void* context) {
    auto& slot=*static_cast<Resolver*>(context);
    slot.address=ip && IP_IS_V4(ip)?ip4_addr_get_u32(ip_2_ip4(ip)):0;
    slot.busy.store(false);
  }
  static void start(void* context) {
    auto& slot=*static_cast<Resolver*>(context);
    ip_addr_t ip{};
    auto rc=dns_gethostbyname_addrtype(slot.name,&ip,done,context,LWIP_DNS_ADDRTYPE_IPV4);
    if(rc!=ERR_INPROGRESS) done(nullptr,rc==ERR_OK?&ip:nullptr,context);
  }
};

struct Socket {
  Probe& probe;
  bool (*pressureOk)(bool);
  int fd=-1;
  uint32_t utc=0,sampled=0;
  Socket(Probe& p,bool (*check)(bool)):probe(p),pressureOk(check) {}
  void closeFd() {if(fd>=0) {::close(fd);fd=-1;}}
  ~Socket() {closeFd();}
  Timing& time() const {return probe.timing;}
  void stage(Stage s) const {probe.observed.store(s);time().enter(s,millis());}
  bool active(bool force=false) const {
    if(probe.stop.load()) time().failure(Result::Cancelled);
    else if(time().deadline(millis())) time().failure(Result::Timeout);
    else if(!pressureOk(force)) time().failure(Result::Memory);
    else return true;
    return false;
  }
  void wait(Timing::Wait kind,uint32_t ms) const {
    const uint32_t before=millis();
    delay(ms);
    time().waited(kind,ms,millis()-before);
  }
  bool pause(uint32_t began,uint32_t limit) const {
    wait(Timing::SocketPoll,5);
    return active() && !expired(millis(),began,limit);
  }
  bool resolve(const char* literal,uint32_t& address) {
    static Resolver slot;
    const uint32_t began=millis();
    if(!active() || slot.busy.exchange(true)) return false;
    slot.name=literal;
    if(tcpip_try_callback(Resolver::start,&slot)!=ERR_OK) {
      slot.busy=false;
      return false;
    }
    while(slot.busy.load()) if(!pause(began,4000)) return false;
    address=slot.address;
    return active() && address;
  }
  bool open(uint32_t address,bool tcp) {
    if(!active(true)) return false;
    fd=::socket(AF_INET,tcp?SOCK_STREAM:SOCK_DGRAM,tcp?IPPROTO_TCP:IPPROTO_UDP);
    if(fd<0 || ::fcntl(fd,F_SETFL,O_NONBLOCK)!=0) return false;
    sockaddr_in peer{};
    peer.sin_family=AF_INET;
    peer.sin_port=htons(tcp?443:123);
    peer.sin_addr.s_addr=address;
    if(!::connect(fd,reinterpret_cast<sockaddr*>(&peer),sizeof(peer))) return true;
    if(errno!=EINPROGRESS) return false;
    const uint32_t began=millis();
    while(pause(began,4000)) {
      fd_set set;
      FD_ZERO(&set);FD_SET(fd,&set);
      timeval tv{};
      int rc=::select(fd+1,nullptr,&set,nullptr,&tv);
      if(rc<0) return false;
      if(!rc) continue;
      int error=0;
      socklen_t n=sizeof(error);
      return !::getsockopt(fd,SOL_SOCKET,SO_ERROR,&error,&n) && !error;
    }
    return false;
  }
  bool sync() {
    uint32_t address;
    stage(Stage::TimeDns);
    if(!resolve("time.cloudflare.com",address)) return false;
    stage(Stage::Ntp);
    if(!open(address,false)) return false;
    uint8_t nonce[8],packet[49]={};
    packet[0]=0x23;
    esp_fill_random(nonce,sizeof(nonce));
    memcpy(packet+40,nonce,sizeof(nonce));
    if(::send(fd,packet,48,MSG_DONTWAIT)!=48) return false;
    const uint32_t began=millis();
    while(pause(began,2500)) {
      int n=::recv(fd,packet,sizeof(packet),MSG_DONTWAIT);
      if(n<0 && (errno==EAGAIN || errno==EWOULDBLOCK)) continue;
      if(n<=0) break;
      utc=ntpTime(packet,size_t(n),nonce);
      sampled=millis();
      break;
    }
    closeFd();
    return utc!=0;
  }
  bool now(struct tm& out) const {
    const time_t t=utc+uint32_t(millis()-sampled)/1000;
    return utc && active() && gmtime_r(&t,&out)!=nullptr;
  }
};
}
