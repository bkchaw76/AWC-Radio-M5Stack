#include "RemoteHttp.h"
#include <cassert>
#include <cstdio>
#include <string>
using namespace remote;
static Result feed(Response& r,const std::string& s) {
  return r.append(reinterpret_cast<const uint8_t*>(s.data()),s.size());
}
int main() {
  Request req{};
  Credentials c{};
  auto encode=[](unsigned char* out,size_t cap,size_t* n,const unsigned char* in,size_t len) {
    assert(len==129 && in[64]==':' && cap>172);
    *n=172;memset(out,'x',*n);return 0;
  };
  assert(!req.make(c,encode));
  memset(c.user,'u',64);memset(c.secret,'s',64);
  assert(req.make(c,encode));
  const std::string request(reinterpret_cast<char*>(req.bytes),req.used);
  assert(request.find("GET /api/stations HTTP/1.1\r\nHost: radio.jdemak.com\r\n")==0);
  assert(request.find("\r\nAuthorization: Basic ")!=std::string::npos);
  assert(request.substr(req.used-4)=="\r\n\r\n");
  req.clear();for(auto byte:req.bytes) assert(!byte);
  const std::string ok="HTTP/1.1 200 OK\r\nContent-Type: application/json; charset=utf-8\r\n";
  const std::string json="[{\"name\":\"A\",\"tracks\":0},{\"name\":\"B\",\"tracks\":1,\"native_stream\":true}]";
  const std::string plain=ok+"Content-Length: "+std::to_string(json.size())+"\r\n\r\n"+json;
  char hex[24];snprintf(hex,sizeof(hex),"%zx",json.size()-3);
  const std::string chunk=ok+"Transfer-Encoding: chunked\r\n\r\n3;v=1\r\n"+json.substr(0,3)+
    "\r\n"+hex+"\r\n"+json.substr(3)+"\r\n0\r\nX-T: done\r\n\r\n";
  for(const auto& msg:{plain,chunk}) {
    for(size_t split=1;split<msg.size();++split) {
      Response r{};
      assert(feed(r,msg.substr(0,split))==Result::Running);
      assert(feed(r,msg.substr(split))==Result::Success);
      JsonDocument doc;assert(r.count(doc)==2);
    }
    Response bytes{};
    for(size_t i=0;i<msg.size();++i)
      assert(feed(bytes,msg.substr(i,1))==(i+1==msg.size()?Result::Success:Result::Running));
  }
  Response eof{};
  assert(feed(eof,ok+"\r\n"+json)==Result::Running);
  assert(eof.eof(false)==Result::Protocol && eof.eof(true)==Result::Success);
  for(const char* field:{"Content-Length: 32769","Content-Length: 2\r\nContent-Length: 2",
       "Content-Length: 2\r\nTransfer-Encoding: chunked","Content-Encoding: gzip",
       "Transfer-Encoding: chunked\r\n\r\nZ","Transfer-Encoding: chunked\r\n\r\nFFFFFFFFF"}) {
    Response bad{};assert(feed(bad,ok+field+"\r\n\r\n")==Result::Protocol);
  }
  Response redir{},unauth{},html{},malformed{};
  assert(feed(redir,"HTTP/1.1 307 Temporary\r\nLocation: https://other.invalid\r\n\r\n")==Result::Redirect);
  assert(feed(unauth,"HTTP/1.1 401 Denied\r\n\r\n")==Result::Auth);
  assert(feed(html,"HTTP/1.1 200 OK\r\nContent-Type: text/html\r\n\r\n")==Result::Protocol);
  assert(feed(malformed,ok+"Content-Length: 2\r\n\r\n[]")==Result::Success);
  JsonDocument doc;assert(!malformed.count(doc));
  puts("PASS bounded authenticated request, fragmented HTTPS framing and catalogue schema");
}
