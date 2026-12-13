#define AWC_WIFI_TEST
#include "WifiProbe.h"
#include <string>
#include <cassert>
using namespace radioWifi;
using std::string;

static bool receive(const string& wire,size_t fragment) {
  Probe p;
  p.data=static_cast<char*>(external(Probe::capacity+1));
  assert(p.data);
  int result=0;
  for(size_t i=0;i<wire.size() && !result;) {
    const size_t n=std::min(fragment,wire.size()-i);
    assert(n<=Probe::capacity+1-p.size);
    memcpy(p.data+p.size,wire.data()+i,n);
    i+=n;
    result=p.received(p.data,n);
    if(result>0) assert(i==wire.size());
  }
  if(!result) result=p.received(p.data,0);
  JsonDocument doc;
  const bool valid=result==1 && p.catalogue(p.data,doc);
  p.end();
  return valid;
}
int main() {
  const string body=R"([{"name":"Emotion 98.3","tracks":42},{"name":"LOVE 972","tracks":0,"category":"Singapore Radio","native_stream":true}])";
  const string head="HTTP/1.1 200 OK\r\nContent-Type: application/json\r\n";
  const string length="Content-Length: "+std::to_string(body.size())+"\r\n";
  const string wire=head+length+"\r\n"+body;
  for(unsigned i=1;i<=wire.size();++i) assert(receive(wire,i));
  assert(receive("HTTP/1.0 200 OK\r\n\r\n"+body,1));
  for(size_t i=0;i<wire.size();++i) assert(!receive(wire.substr(0,i),3));
  for(const char* status:{"HTTP/1.0 2000","HTTP/1.1 503","HTTP/1.x 200","HTTP/2.0 200"})
    assert(!receive(string(status)+" Err\r\n\r\n"+body,2));
  for(const char* field:{"Content-Length: 0","Content-Length: -1","Content-Length: 4294967297",
                         "Content-Length: 1x","Transfer-Encoding: chunked","NoColon"})
    assert(!receive(head+field+"\r\n\r\n"+body,5));
  assert(!receive(head+length+length+"\r\n"+body,1));
  assert(!receive(wire+"x",wire.size()+1));
  for(const char* bad:{"", " ", "[", "[]", "{}", "[{}]", "[null]", "[{'name':'X'}]",
        R"({"error":"unavailable"})", R"([{"name":"X"}])", R"([{"name":" ","tracks":0}])",
        R"([{"name":"A","tracks":-3}])", R"([{"name":"A","tracks":0}] junk)"})
    assert(!receive(head+"\r\n"+bad,2));
  assert(!receive(head+"X: "+string(2048,'x')+"\r\n\r\n"+body,256));
  string limit=head+"\r\n"+body;
  limit.resize(Probe::capacity,' ');
  assert(receive(limit,2048));
  assert(!receive(limit+"x",2048));
  // Exercise poll() over a local socket pair with an empty receive queue.
  int pair[2];
  assert(!socketpair(AF_UNIX,SOCK_STREAM,0,pair));
  Probe p;
  p.fd=pair[0];
  p.data=static_cast<char*>(external(Probe::capacity+1));
  assert(p.poll(1500)==-1);
  p.connected=true;
  assert(!p.poll(1) && !p.poll(2));
  assert(write(pair[1],wire.data(),10)==10 && !p.poll(3));
  assert(!p.poll(4499) && p.poll(4500)==-1);
  p.end();
  close(pair[1]);
  assert(!fake::allocations);
  std::puts("PASS incremental catalogue framing, strict status, schema, EOF and deadlines");
}
