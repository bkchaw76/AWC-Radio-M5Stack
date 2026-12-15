#pragma once
#include <algorithm>
#ifdef AWC_WIFI_TEST
#include <arpa/inet.h>
#include <sys/socket.h>
#else
#include <lwip/sockets.h>
#endif
#include <fcntl.h>
#include <unistd.h>
#include <errno.h>
#include <strings.h>
#include "WifiScanAdapter.h"
#include "WifiResponse.h"
#ifdef AWC_WG02
#include "wg/Manager.h"
#endif

namespace radioWifi {
// No DNS, redirects, new worker, or synchronous URLStream login. HTTP/1.0
// requests a close-delimited response. Both paths verify the same catalogue.
struct CatalogueAllocator : ArduinoJson::Allocator {
  void* allocate(size_t n) override {return external(n);}
  void deallocate(void* p) override {heap_caps_free(p);}
  void* reallocate(void* p,size_t n) override {
    return heap_caps_realloc(p,n,MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT);
  }
};
struct Probe : CatalogueResponse {
  int fd=-1;
  char* data=nullptr;
  size_t sent=0;
  uint32_t start=0;
  bool connected=false;
  void closeSocket() {if(fd>=0) ::close(fd);fd=-1;}
  void end() {closeSocket();heap_caps_free(data);data=nullptr;}
#ifdef AWC_WG02
  uint32_t waitingSince=0;
  bool begin(uint32_t now) {
    end();
    wg02::network();
    waitingSince=now;
    return true;
  }
  int poll(uint32_t now) {
    if(fd<0 && !wg02::selectStream(false)) {
      return wg02::canTry() && now-waitingSince<30000 ? 0 : -1;
    }
    int result=(fd>=0 || dial(now))?readReply(now):-1;
    if(result<0 && wg02::isLan()) {
      end();
      wg02::useTunnel();
      waitingSince=now;
      return 0;
    }
    return result;
  }
  bool dial(uint32_t now) {
#else
  bool begin(uint32_t now) {
#endif
    end();
    start=now;size=payload=sent=expected=0;connected=false;
    data=static_cast<char*>(external(capacity+1));
    if(!data) return false;
    fd=::socket(AF_INET,SOCK_STREAM,IPPROTO_TCP);
    sockaddr_in peer{};
    peer.sin_family=AF_INET;
    peer.sin_port=htons(8088);
    peer.sin_addr.s_addr=htonl(0xc0a80808u);
    if(fd<0 || ::fcntl(fd,F_SETFL,O_NONBLOCK)<0) return false;
    const int rc=::connect(fd,reinterpret_cast<sockaddr*>(&peer),sizeof(peer));
    return !rc || errno==EINPROGRESS;
  }
#ifdef AWC_WG02
  int readReply(uint32_t now) {
#else
  int poll(uint32_t now) {
#endif
    if(fd<0 || now-start>=4500) return -1;
    if(!connected) {
      if(now-start>=1500) return -1;
      fd_set sockets;
      FD_ZERO(&sockets);FD_SET(fd,&sockets);
      timeval tv{};
      int rc=::select(fd+1,nullptr,&sockets,nullptr,&tv);
      if(rc<=0) return rc;
      int error=0;
      socklen_t len=sizeof(error);
      if(::getsockopt(fd,SOL_SOCKET,SO_ERROR,&error,&len) || error) return -1;
      connected=true;
    }
    static const char request[]="GET /api/stations HTTP/1.0\r\nHost: 192.168.8.8:8088\r\n"
                                "Accept: application/json\r\nConnection: close\r\n\r\n";
    if(sent<sizeof(request)-1) {
      int n=::send(fd,request+sent,sizeof(request)-1-sent,MSG_DONTWAIT);
      if(n<0) return errno==EAGAIN || errno==EWOULDBLOCK?0:-1;
      sent+=n;
      return 0;
    }
    // At the exact limit, reserve the sentinel for an EOF/overflow check.
    const size_t room=size==capacity?1:capacity-size;
    int n=::recv(fd,data+size,std::min<size_t>(room,2048),MSG_DONTWAIT);
    if(n<0) return errno==EAGAIN || errno==EWOULDBLOCK?0:-1;
    return received(data,size_t(n));
  }
};
}
