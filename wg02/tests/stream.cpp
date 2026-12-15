#include "Policy.h"
#include "VpnResponse.h"
#include <cassert>
#include <string>
#include <algorithm>

using namespace wg02;
static const char url[]="http://192.168.8.8:8088/api/stations/Emotion%2098.3/stream?codec=aac&bitrate=128";
struct IO {
    std::string input,output;
    unsigned limit=4096;
    int idle=0,connection=1;
    int connected() {return connection;}
    int writeSome(const char* p,unsigned n) {
        unsigned written=std::min(n,limit);
        output.append(p,written);return int(written);
    }
    int fetch(uint8_t* p,unsigned n) {
        if(input.empty()) return idle;
        n=std::min(std::min(n,limit),unsigned(input.size()));
        memcpy(p,input.data(),n);input.erase(0,n);return int(n);
    }
};
int main() {
    RadioChunks c;
    Stream s;
    IO io;
    assert(!s.start("http://192.168.8.8:8088.evil/api/stations/a",0));
    assert(!s.start("http://192.168.8.8:8088/api/stations/a\r\nInjected",0));
    for(unsigned size:{1u,2u,7u,128u,1536u}) {
        io=IO{};io.limit=size;
        assert(s.start(url,0));
        io.input="HTTP/1.1 200 OK\r\nTransfer-encoding: Chunked \r\n\r\n"
                 "3;tag=1\r\nabc\r\n2\r\nde\r\n0\r\n\r\n";
        std::string body;
        for(unsigned t=1;t<1000;++t) {
            if(t%4==0) continue;
            s.pump(io,t,c);
            if(s.step==Stream::Audio) {
                uint8_t buf[2];
                if(s.offered(c)>0) {
                    const int n=s.payload(c,buf,sizeof(buf));
                    body.append(reinterpret_cast<char*>(buf),n);
                }
                if(c.terminal()) break;
            }
        }
        assert(io.output=="GET /api/stations/Emotion%2098.3/stream?codec=aac&bitrate=128 HTTP/1.1\r\n"
                          "Host: 192.168.8.8:8088\r\nAccept: */*\r\nConnection: close\r\n\r\n");
        assert(body=="abcde" && c.phase()==RadioChunks::Phase::Done && s.status==200);
    }
    auto header=[&](const std::string& reply) {
        io=IO{};io.input=reply;
        assert(s.start(url,0));s.pump(io,0,c);s.pump(io,1,c);
    };
    header("HTTP/1.1 401 Unauthorized\r\nContent-Length: 0\r\n\r\n");
    assert(s.step==Stream::Failed && s.status==401 && !strcmp(s.reason,"http-status"));
    header("HTTP/1.1 302 Found\r\nLocation: http://other/\r\n\r\n");
    assert(s.step==Stream::Failed && s.status==302);
    header("");s.pump(io,2999,c);assert(s.step==Stream::Headers);
    s.pump(io,3000,c);assert(!s.status && !strcmp(s.reason,"header-timeout"));
    header("HTTP/1.1 200");
    io.idle=-2;s.pump(io,30,c);assert(s.step==Stream::Failed && !strcmp(s.reason,"tcp-eof"));
    header("HTTP/1.1 200 OK\r\nTest: "+std::string(4096,'x')+"\r\n\r\n");
    s.pump(io,2,c);s.pump(io,3,c);assert(!strcmp(s.reason,"header-size"));
    header("HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\nContent-Length: 4\r\n\r\n");
    assert(s.step==Stream::Failed);
    header("HTTP/1.0 200 OK\r\n\r\nfirst");
    assert(s.step==Stream::Audio && s.offered(c)==5);
    uint8_t data[8];
    assert(s.payload(c,data,sizeof(data))==5 && !memcmp(data,"first",5));
    io.idle=-1;s.pump(io,5,c);assert(!strcmp(s.reason,"recv-error"));
    io=IO{};io.connection=0;
    s.start(url,0);s.pump(io,1500,c);assert(!strcmp(s.reason,"tcp-timeout"));
    io.connection=1;io.limit=0;
    s.start(url,0);s.pump(io,10,c);s.pump(io,1510,c);assert(!strcmp(s.reason,"send-timeout"));
    HttpRetry retry;
    for(unsigned wait:{250u,500u,1000u,2000u,3000u,3000u}) {
        uint32_t now=0xffffff80;
        retry.failed(now);
        assert(!retry.dueNow(now+wait-1) && retry.dueNow(now+wait));
    }
    retry.reset();assert(retry.dueNow(0));
    for(unsigned id=1;id<101;++id) {
        assert(currentLink(id,id,id) && !currentLink(id,0,id) && !currentLink(id,id,id+1));
        assert(!currentLink(0,0,0) && !currentLink(id+1,id,id+1));
        assert(!liveEpoch(id,id,Remote,false) && !liveEpoch(id,id+1,Remote,true));
        assert(!shouldRevoke(true,false,false) && !shouldRevoke(false,true,false));
        assert(shouldRevoke(false,false,false) && !shouldRevoke(false,false,true));
        for(Route route:{Lan,Remote,Public,Remote}) {
            assert(prefill(route==Remote,32768)==(route==Remote?102400u:32768u));
        }
    }
    assert(!publicAddress(0xc0a80808) && !publicAddress(0xac100002) && publicAddress(0x08080808));
    puts("PASS WG streaming, status vs timeout, short sends, chunk splits, restart, bounded retry, prefill and revocation");
}
