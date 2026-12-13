#pragma once
#include <algorithm>
#include <lwip/sockets.h>
#include <fcntl.h>
#include <unistd.h>
#include <errno.h>
#include <strings.h>
#include "WifiScanAdapter.h"

namespace radioWifi {
// No DNS, redirects, new worker, or synchronous URLStream login. HTTP/1.0
// requests a close-delimited response. Only boot needs the complete catalogue.
struct Probe {
  static constexpr size_t headerMax=2048, bootMax=192*1024;
  int fd=-1;
  char* data=nullptr;
  size_t size=0, payload=0, sent=0, expected=0;
  uint32_t start=0;
  bool boot=false, connected=false;
  void closeSocket() {if(fd>=0) ::close(fd);fd=-1;}
  void end() {closeSocket();heap_caps_free(data);data=nullptr;}
  bool begin(uint32_t now,bool startup) {
    end();
    boot=startup;start=now;size=payload=sent=expected=0;connected=false;
    data=static_cast<char*>(external((boot?bootMax:headerMax+512)+1));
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
  int poll(uint32_t now) {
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
    const size_t cap=boot?bootMax:headerMax+512;
    if(size>=cap) return -1;
    int n=::recv(fd,data+size,std::min<size_t>(cap-size,2048),MSG_DONTWAIT);
    if(n<0) return errno==EAGAIN || errno==EWOULDBLOCK?0:-1;
    if(!n) return payload && size>payload && !expected?1:-1;
    size+=n;
    data[size]=0;
    if(!payload) {
      char* e=strstr(data,"\r\n\r\n");
      if(!e) return size>=headerMax?-1:0;
      if(e-data<12 || strncmp(data,"HTTP/1.",7) || strncmp(data+8," 200",4)) return -1;
      payload=e-data+4;
      if(payload>headerMax) return -1;
      for(char* line=strstr(data,"\r\n")+2;line<e;line=strstr(line,"\r\n")+2) {
        if(!strncasecmp(line,"Transfer-Encoding:",18)) return -1;
        if(strncasecmp(line,"Content-Length:",15)) continue;
        char* p=line+15;
        while(*p==' ' || *p=='\t') ++p;
        if(expected) return -1;
        while(*p>='0' && *p<='9') {
          expected=expected*10+unsigned(*p++-'0');
          if(expected>bootMax-payload) return -1;
        }
        if(!expected || *p!='\r') return -1;
      }
    }
    if(boot && expected && size>=payload+expected) return size==payload+expected?1:-1;
    if(!boot) {
      for(size_t i=payload;i<size;++i) {
        if(strchr(" \t\r\n",data[i])) continue;
        return data[i]=='[' || data[i]=='{'?1:-1;
      }
    }
    return 0;
  }
};
}
