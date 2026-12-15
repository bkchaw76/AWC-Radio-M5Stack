#include "Profile.h"
#include "Reply.h"
#include "../../src/UdpArtwork.h"
#include <cassert>
#include <cstdio>
#include <string>
#include <sys/random.h>

static wg_workspace work;
extern "C" {
struct wg_workspace *wg_work=&work;
uint32_t wireguard_sys_now() {return 12345;}
void wireguard_random_bytes(void *p,size_t n) {assert(getrandom(p,n,0)==ssize_t(n));}
void wireguard_tai64n_now(uint8_t *p) {memset(p,1,12);}
bool wireguard_is_under_load() {return false;}
}
using namespace proof;
static void in(void *p,size_t n){assert(fread(p,1,n,stdin)==n);}
static void out(const void *p,size_t n){assert(fwrite(p,1,n,stdout)==n);fflush(stdout);}
int main() {
    // CI supplies disposable, per-run material via private pipes.
    Settings cfg{};
    uint8_t data[wifiBytes+limit+1]={};
    uint32_t bytes;
    in(&bytes,4);assert(bytes<=limit);
    std::string profile(bytes,' ');
    in(&profile[0],bytes);
    auto parse=[&](std::string text) {
        data[0]='a';
        if(text.size()<=limit) memcpy(data+wifiBytes,text.data(),text.size());
        return cfg.parse(data,wifiBytes+text.size());
    };
    assert(crc("123456789",9)==0xcbf43926);
    assert(parse(profile+"\nDNS = 192.168.8.1"));
    assert(parse(profile+"\n[Peer]"));
    assert(parse(profile+"\nEndpoint = invalid"));
    assert(parse(profile+"\nPostUp = ignored"));
    auto replace=[&](std::string from,std::string to) {
        return parse(std::string(profile).replace(profile.find(from),from.length(),to));
    };
    assert(replace("192.168.8.0/24","0.0.0.0/0"));
    assert(replace("192.168.8.0/24","192.168.8.9/32"));
    assert(!replace("192.168.8.0/24","192.168.8.8/32"));
    assert(replace("51820","65536"));
    assert(replace("PrivateKey = ","PrivateKey = !"));
    assert(replace("25\r\n#end","65536\r\n#end"));
    assert(!parse(profile+std::string(limit-profile.size(),' ')));
    assert(parse(profile+std::string(limit-profile.size()+1,' ')));
    assert(!parse(profile) && cfg.valid() && cfg.interval()==25 && cfg.remotePort()==51820);
    cfg.priv[0]^=1;assert(!cfg.valid());cfg.priv[0]^=1;
    Protocol proto{};
    assert(proto.init(cfg.priv,cfg.pub,cfg.psk));
    message_handshake_initiation hello{};
    assert(proto.begin(hello));
    out(&hello,sizeof(hello));
    uint8_t wire[maxPacket]={}, plain[mtu]={};
    in(wire,92);
    wire[8]^=1;assert(!proto.accept(wire,92));wire[8]^=1;
    assert(!proto.accept(wire,91));
    assert(proto.accept(wire,92));
    assert(!proto.accept(wire,92));
    memcpy(wire+16,"WG.01",5);
    assert(proto.seal(wire,5)==48);
    out(wire,48);
    in(wire,48);
    bool replay=false;
    wire[47]^=1;assert(!proto.open(plain,wire,48,&replay) && !replay);wire[47]^=1;
    assert(proto.open(plain,wire,48) && !memcmp(plain,"reply",5));
    assert(!proto.open(plain,wire,48,&replay) && replay);
    // Rotate the key and accept one in-flight packet from the previous epoch.
    assert(proto.begin(hello));
    out(&hello,sizeof(hello));
    in(wire,92);
    assert(proto.accept(wire,92));
    assert(proto.seal(wire,0)==32);
    out(wire,32);
    in(wire,48);
    assert(proto.open(plain,wire,48) && !memcmp(plain,"prior",5));
    assert(!proto.open(plain,wire,48,&replay) && replay);
    in(wire,48);
    assert(proto.open(plain,wire,48) && !memcmp(plain,"fresh",5));
    assert(!proto.open(plain,wire,48));
    uint8_t packet[48]={0x45,0,0,40,0,0,0,0,64,6,0,0,192,168,8,8};
    memcpy(packet+16,cfg.local,4);
    assert(inner(packet,48,cfg.local,true));
    packet[14]=30;assert(!inner(packet,48,cfg.local,true));
    packet[14]=8;packet[6]=32;assert(!inner(packet,48,cfg.local,true));
    artworkUdp::Assembly image{};
    uint8_t artId[16];memset(artId,'A',sizeof(artId));image.begin(artId);
    for(unsigned i=0;i<2;++i) {
        uint32_t n;in(&n,4);assert(n<=maxPacket && n>=overhead+28);
        in(wire,n);
        assert(proto.open(plain,wire,n) && inner(plain,n-overhead,cfg.local,true));
        const unsigned len=(plain[2]<<8)|plain[3];
        assert(image.accept(plain+28,len-28,99,100));
        plain[21]^=1;assert(!inner(plain,n-overhead,cfg.local,true));plain[21]^=1;
        plain[15]^=1;assert(!inner(plain,n-overhead,cfg.local,true));plain[15]^=1;
        plain[25]^=1;assert(!inner(plain,n-overhead,cfg.local,true));
        assert(!proto.open(plain,wire,n,&replay) && replay);
    }
    assert(image.verified());
    Reply reply{};
    std::string ok="HTTP/1.1 200 OK\r\nContent-Length: 4\r\n\r\n[{}]";
    for(unsigned char c:ok) assert(reply.feed(&c,1));
    assert(reply.ok());
    Reply bad{};
    ok[9]='3';assert(!bad.feed((const uint8_t*)ok.data(),ok.size()));
}
