#pragma once
#include <ArduinoJson.h>
#include <cstring>
#include <strings.h>
#include <cstdint>

namespace radioWifi {
// Only the fixed /api/stations JSON endpoint. No streaming/chunk parser here.
struct CatalogueResponse {
  static constexpr size_t headerMax=2048, capacity=192*1024;
  size_t size=0, payload=0, expected=0;
  static bool space(char c) {return c==' ' || c=='\t' || c=='\r' || c=='\n';}
  bool headers(const char* data,const char* end) {
    if(end-data<12 || (memcmp(data,"HTTP/1.0 200",12) && memcmp(data,"HTTP/1.1 200",12)) ||
       (data[12]!=' ' && data[12]!='\r')) return false;
    const char* line=data;
    while(line<end) {
      const char* e=strstr(line,"\r\n");
      if(!e || e>end) return false;
      for(auto p=line;p<e;++p) if(uint8_t(*p)<32 && *p!='\t') return false;
      if(line!=data) {
        const char* key=line;
        while(key<e && *key!=':') {
          if(uint8_t(*key)<=32 || uint8_t(*key)>=127) return false;
          ++key;
        }
        if(key==line || key==e) return false;
        auto p=key+1;
        while(p<e && (*p==' ' || *p=='\t')) ++p;
        if(!strncasecmp(line,"Transfer-Encoding:",18) ||
           !strncasecmp(line,"Content-Encoding:",17)) return false;
        if(!strncasecmp(line,"Content-Length:",15)) {
          if(expected || p==e) return false;
          while(p<e && *p>='0' && *p<='9') {
            expected=expected*10+unsigned(*p++-'0');
            if(expected>capacity-payload) return false;
          }
          while(p<e && (*p==' ' || *p=='\t')) ++p;
          if(!expected || p!=e) return false;
        }
      }
      line=e+2;
    }
    return true;
  }
  // The caller appends directly to the bounded receive buffer (+1 sentinel).
  // Only an exact declared body or an actual EOF can finish the message.
  int received(char* data,size_t n) {
    if(!n) return payload && size>payload && !expected?1:-1;
    if(n>capacity-size || memchr(data+size,0,n)) return -1;
    size+=n;
    data[size]=0;
    if(!payload) {
      const char* end=strstr(data,"\r\n\r\n");
      if(!end) return size>=headerMax?-1:0;
      payload=size_t(end-data)+4;
      if(payload>headerMax || !headers(data,end)) return -1;
    }
    if(expected && size>=payload+expected) return size==payload+expected?1:-1;
    return 0;
  }
  // ArduinoJson permits single quotes, unquoted keys and trailing input.
  // Constrain this endpoint to one array of flat station objects.
  static bool syntax(const char* p,const char* end) {
    auto skip=[&](){while(p<end && space(*p)) ++p;};
    auto token=[&](char c){
      skip();
      if(p==end || *p!=c) return false;
      ++p;
      return true;
    };
    auto stringValue=[&](){
      if(!token('"')) return false;
      while(p<end) {
        if(uint8_t(*p)<32) return false;
        if(*p=='"') {++p;return true;}
        if(*p++=='\\') {
          if(p==end || !strchr("\"\\/bfnrtu",*p)) return false;
          if(*p++=='u') {
            for(int i=0;i<4;++i) {
              if(p==end || !strchr("0123456789abcdefABCDEF",*p)) return false;
              ++p;
            }
          }
        }
      }
      return false;
    };
    if(!token('[')) return false;
    do {
      if(!token('{')) return false;
      do {
        if(!stringValue() || !token(':')) return false;
        skip();
        if(p==end) return false;
        if(*p=='"') {if(!stringValue()) return false;}
        else if(end-p>=4 && !memcmp(p,"true",4)) p+=4;
        else if(end-p>=5 && !memcmp(p,"false",5)) p+=5;
        else if(*p=='0') ++p;
        else if(*p>='1' && *p<='9') {do {++p;} while(p<end && *p>='0' && *p<='9');}
        else return false;
      } while(token(','));
      if(!token('}')) return false;
    } while(token(','));
    if(!token(']')) return false;
    skip();
    return p==end;
  }
  bool catalogue(const char* data,JsonDocument& doc) const {
    if(!payload || size<=payload || (expected && size-payload!=expected) ||
       !syntax(data+payload,data+size) ||
       deserializeJson(doc,data+payload,size-payload) || !doc.is<JsonArray>()) return false;
    JsonArray rows=doc.as<JsonArray>();
    if(!rows.size() || rows.size()>128) return false;
    for(JsonObject row:rows) {
      const char* name=row["name"];
      if(!name || !*name || !row["tracks"].is<unsigned>() ||
         (row["category"].isNull()==false && !row["category"].is<const char*>()) ||
         (row["native_stream"].isNull()==false && !row["native_stream"].is<bool>())) return false;
      bool visible=false;
      for(auto p=name;*p;++p) if(!space(*p)) visible=true;
      if(!visible) return false;
    }
    return true;
  }
};
}
