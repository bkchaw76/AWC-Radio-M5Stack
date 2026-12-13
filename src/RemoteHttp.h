#pragma once
#include "RemoteAccess.h"
#include "RadioChunks.h"
#include "WifiResponse.h"

namespace remote {
// Not a general URL client. No URL, Host, redirect target or headers come from
// the caller. The only caller constructs this *after* successful verification.
struct Request {
  unsigned char bytes[384];
  size_t used;
  template<class Encode> bool make(const Credentials& c,Encode encode) {
    clear();
    if(!c.valid()) return false;
    constexpr char prefix[]="GET /api/stations HTTP/1.1\r\nHost: radio.jdemak.com\r\n"
      "Accept: application/json\r\nAccept-Encoding: identity\r\n"
      "Connection: close\r\nAuthorization: Basic ";
    unsigned char raw[129];
    size_t u=strlen(c.user),p=strlen(c.secret);
    memcpy(raw,c.user,u);raw[u]=':';memcpy(raw+u+1,c.secret,p);
    memcpy(bytes,prefix,sizeof(prefix)-1);
    size_t length=0;
    const int rc=encode(bytes+sizeof(prefix)-1,sizeof(bytes)-sizeof(prefix)-4,&length,raw,u+p+1);
    radioWifi::wipe(raw,sizeof(raw));
    if(rc || length!=4*((u+p+3)/3)) {clear();return false;}
    used=sizeof(prefix)-1+length;
    memcpy(bytes+used,"\r\n\r\n",4);
    used+=4;
    return true;
  }
  void clear() {radioWifi::wipe(this,sizeof(*this));}
};

// Private state, never the radio's parser. Keep decoded text behind a one-byte
// sentinel to reuse .56's bounded JSON syntax and station schema validation.
struct Response {
  static constexpr size_t maxBody=32*1024;
  static constexpr size_t maxHeader=4096;
  char header[maxHeader+1],data[maxBody+2];
  size_t head=0,total=0;
  bool ready=false,chunked=false;
  RadioChunks chunks;
  radioWifi::CatalogueResponse json;
  struct Input {
    const uint8_t* p;
    size_t n;
    int available() const {return int(n);}
    int read() {if(!n) return -1;--n;return *p++;}
    int read(uint8_t* out,size_t size) {
      if(size>n) return -1;
      memcpy(out,p,size);n-=size;p+=size;return int(size);
    }
  };
  Result parse() {
    if(head<16 || (memcmp(header,"HTTP/1.1 ",9) && memcmp(header,"HTTP/1.0 ",9)) ||
       (header[12]!=' ' && header[12]!='\r')) return Result::Protocol;
    if(header[9]=='3') return Result::Redirect;
    if(!memcmp(header+9,"401",3) || !memcmp(header+9,"403",3)) return Result::Auth;
    if(memcmp(header+9,"200",3)) return Result::Protocol;
    char* line=strstr(header,"\r\n")+2;
    bool type=false;
    while(*line!='\r') {
      char* end=strstr(line,"\r\n");
      if(!end) return Result::Protocol;
      char* sep=static_cast<char*>(memchr(line,':',size_t(end-line)));
      if(!sep || sep==line) return Result::Protocol;
      for(char* p=line;p<sep;++p) if(*p<=32 || uint8_t(*p)>=127) return Result::Protocol;
      *sep++=0;
      while(sep<end && (*sep==' ' || *sep=='\t')) ++sep;
      char* tail=end;
      while(tail>sep && (tail[-1]==' ' || tail[-1]=='\t')) --tail;
      *tail=0;
      if(!strcasecmp(line,"Content-Length")) {
        if(json.expected || chunked || !*sep) return Result::Protocol;
        for(;*sep;++sep) {
          if(*sep<'0' || *sep>'9') return Result::Protocol;
          json.expected=json.expected*10+unsigned(*sep-'0');
          if(json.expected>maxBody) return Result::Protocol;
        }
        if(!json.expected) return Result::Protocol;
      } else if(!strcasecmp(line,"Transfer-Encoding")) {
        if(json.expected || chunked || strcasecmp(sep,"chunked")) return Result::Protocol;
        chunked=true;chunks.reset(true);
      } else if(!strcasecmp(line,"Content-Encoding")) {
        if(strcasecmp(sep,"identity")) return Result::Protocol;
      } else if(!strcasecmp(line,"Content-Type")) {
        if(type || strncasecmp(sep,"application/json",16) ||
            (sep[16] && sep[16]!=';')) return Result::Protocol;
        type=true;
      }
      line=end+2;
    }
    if(!type) return Result::Protocol;
    ready=true;
    json.payload=json.size=1;
    return Result::Running;
  }
  Result append(const uint8_t* src,size_t n) {
    if(n>65536-total) return Result::Protocol;
    total+=n;
    while(n && !ready) {
      uint8_t c=*src++;--n;
      if(head>=maxHeader || (c<32 && c!='\r' && c!='\n' && c!='\t') ||
         (c=='\n' && (!head || header[head-1]!='\r')) ||
         (head && header[head-1]=='\r' && c!='\n')) return Result::Protocol;
      header[head++]=char(c);
      if(head>=4 && !memcmp(header+head-4,"\r\n\r\n",4)) {
        header[head]=0;
        Result r=parse();
        if(r!=Result::Running) return r;
      }
    }
    if(!ready) return Result::Running;
    Input in{src,n};
    while(in.n) {
      const size_t before=in.n;
      const int k=chunked?chunks.available(in):in.available();
      if(k>0) {
        if(size_t(k)>maxBody+1-json.size) return Result::Protocol;
        auto out=reinterpret_cast<uint8_t*>(data+json.size);
        if((chunked?chunks.read(in,out,k):in.read(out,k))!=k || memchr(out,0,k))
          return Result::Protocol;
        json.size+=size_t(k);
      }
      if(chunked && chunks.terminal())
        return !in.n && chunks.phase()==RadioChunks::Phase::Done?Result::Success:Result::Protocol;
      if(in.n>=before) return Result::Protocol;
    }
    if(json.expected && json.size>=json.expected+1)
      return json.size==json.expected+1?Result::Success:Result::Protocol;
    return Result::Running;
  }
  Result eof(bool closeNotify) const {
    return closeNotify && ready && !chunked && !json.expected && json.size>1
      ?Result::Success:Result::Protocol;
  }
  unsigned count(JsonDocument& doc) {
    data[json.size]=0;
    return json.catalogue(data,doc) && !doc.overflowed()?unsigned(doc.as<JsonArray>().size()):0;
  }
};
}
