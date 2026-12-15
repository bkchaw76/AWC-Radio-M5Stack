#pragma once
#include <lwip/sockets.h>
#include <fcntl.h>
#include <unistd.h>
#include <errno.h>
#include "Manager.h"
#include "VpnResponse.h"

namespace wg02 {
struct RadioSocket : Stream {
    int fd=-1,error=0;
    unsigned generation=0,opens=0,closes=0;
    void release() {
        if(fd>=0) {::close(fd);fd=-1;++closes;}
        generation=0;step=Idle;
    }
    void begin(const char* url,unsigned id,uint32_t now) {
        release();
        generation=id;error=0;
        if(!start(url,now)) return;
        fd=::socket(AF_INET,SOCK_STREAM,IPPROTO_TCP);
        if(fd<0) {error=errno;fail("socket");return;}
        ++opens;
        if(::fcntl(fd,F_SETFL,O_NONBLOCK)<0 || (dialRemote(fd,id) && errno!=EINPROGRESS)) {
            error=errno;fail("dial");
        }
    }
    int connected() {
        fd_set writable;
        FD_ZERO(&writable);FD_SET(fd,&writable);
        timeval tv{};
        int n=::select(fd+1,nullptr,&writable,nullptr,&tv);
        if(n<0) error=errno;
        if(n<=0) return n;
        socklen_t len=sizeof(error);
        if(::getsockopt(fd,SOL_SOCKET,SO_ERROR,&error,&len)) {error=errno;return -1;}
        if(error) return -1;
        if(!verifyRemote(fd,generation)) {error=ENETUNREACH;return -1;}
        return 1;
    }
    int result(int n) {
        if(n>=0) return n;
        if(errno==EAGAIN || errno==EWOULDBLOCK || errno==EINTR) return 0;
        error=errno;return -1;
    }
    int writeSome(const char* p,unsigned n) {return result(::send(fd,p,n,MSG_DONTWAIT));}
    int fetch(uint8_t* p,unsigned n) {
        int got=::recv(fd,p,n,MSG_DONTWAIT);
        return got==0?-2:result(got);
    }
    void advance(uint32_t now,RadioChunks& chunks) {
        if(!streamCurrent(generation)) {fail("revoked");return;}
        pump(*this,now,chunks);
    }
};
}
