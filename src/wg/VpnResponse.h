#pragma once
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include "../RadioChunks.h"

namespace wg02 {
// Owned by awc-http, not the VPN pump. The staging area survives the end
// of the headers so the first body bytes and partial chunk syntax survive.
struct Stream {
    enum Step { Idle, Dial, SendRequest, Headers, Audio, Failed };
    Step step=Idle;
    char text[4097];
    uint8_t packet[1536];
    unsigned head=0,end=0,used=0,sent=0,requestSize=0,status=0;
    uint32_t since=0,firstMs=0;
    const char* reason="idle";
    bool chunked=false;
    void fail(const char* why) {reason=why;step=Failed;}
    bool start(const char* url,uint32_t now) {
        static const char base[]="http://192.168.8.8:8088";
        head=end=used=sent=status=requestSize=firstMs=0;
        since=now;chunked=false;
        if(!url || strncmp(url,base,sizeof(base)-1) ||
           strncmp(url+sizeof(base)-1,"/api/stations/",14) || strpbrk(url," \r\n\t") || strlen(url)>=512) {
            fail("bad-url");return false;
        }
        const int n=snprintf(text,sizeof(text),"GET %s HTTP/1.1\r\nHost: 192.168.8.8:8088\r\n"
            "Accept: */*\r\nConnection: close\r\n\r\n",url+sizeof(base)-1);
        if(n<=0 || unsigned(n)>=sizeof(text)) {fail("request-size");return false;}
        requestSize=unsigned(n);step=Dial;reason="tcp";return true;
    }
    bool parse() {
        if(used<16 || (strncmp(text,"HTTP/1.1 ",9) && strncmp(text,"HTTP/1.0 ",9))) return false;
        for(unsigned i=9;i<12;++i) {
            if(text[i]<'0' || text[i]>'9') return false;
            status=status*10+unsigned(text[i]-'0');
        }
        if(text[12]!=' ' && text[12]!='\r') return false;
        bool length=false;
        for(char* p=strstr(text,"\r\n")+2;*p!='\r';) {
            char* next=strstr(p,"\r\n");
            if(!next) return false;
            *next=0;
            char* split=strchr(p,':');
            if(!split || split==p) return false;
            *split++=0;
            while(*split==' ' || *split=='\t') ++split;
            for(char* tail=next;tail>split && (tail[-1]==' ' || tail[-1]=='\t');) *--tail=0;
            if(!strcasecmp(p,"Transfer-Encoding")) {
                if(chunked || strcasecmp(split,"chunked")) return false;
                chunked=true;
            } else if(!strcasecmp(p,"Content-Length")) length=true;
            else if(!strcasecmp(p,"Content-Encoding") && strcasecmp(split,"identity")) return false;
            p=next+2;
        }
        return !(length && chunked);
    }
    int available() const {return int(end-head);}
    int read() {return head==end?-1:packet[head++];}
    int read(uint8_t* out,size_t n) {
        if(n>end-head) n=end-head;
        memcpy(out,packet+head,n);head+=unsigned(n);return int(n);
    }
    // IO returns zero for would-block, negative for failure or EOF.
    template<class IO> void pump(IO& io,uint32_t now,RadioChunks& chunks) {
        if(step==Dial) {
            if(now-since>=1500) {fail("tcp-timeout");return;}
            int ok=io.connected();
            if(ok<0) {fail("tcp-error");return;}
            if(!ok) return;
            since=now;step=SendRequest;
        }
        if(step==SendRequest) {
            if(now-since>=1500) {fail("send-timeout");return;}
            int n=io.writeSome(text+sent,requestSize-sent);
            if(n<0) {fail("send-error");return;}
            sent+=unsigned(n);
            if(sent!=requestSize) return;
            since=now;step=Headers;return;
        }
        if(step!=Headers && step!=Audio) return;
        if(step==Headers && now-since>=3000) {fail("header-timeout");return;}
        if(head==end) {
            int n=io.fetch(packet,sizeof(packet));
            if(n<0) {fail(n==-2?"tcp-eof":"recv-error");return;}
            if(!n) return;
            head=0;end=unsigned(n);
            if(step==Headers && !used) firstMs=now-since;
        }
        while(step==Headers && head<end) {
            const int c=read();
            if(used==sizeof(text)-1) {fail("header-size");return;}
            if(!c || (c=='\n' && (!used || text[used-1]!='\r')) ||
               (used && text[used-1]=='\r' && c!='\n')) {fail("header-syntax");return;}
            text[used++]=char(c);
            if(used>=4 && !memcmp(text+used-4,"\r\n\r\n",4)) {
                text[used]=0;
                if(!parse()) {fail("header-syntax");return;}
                if(status!=200) {fail("http-status");return;}
                chunks.reset(chunked);step=Audio;reason="stream";
            }
        }
    }
    int offered(RadioChunks& chunks) {return chunked?chunks.available(*this):available();}
    int payload(RadioChunks& chunks,uint8_t* out,size_t n) {
        return chunked?chunks.read(*this,out,n):read(out,n);
    }
};
}
