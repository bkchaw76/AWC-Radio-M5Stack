// WG.01 is a finite, initiator-only WireGuard connectivity test.
#include <Arduino.h>
#include <WiFi.h>
#include <esp_heap_caps.h>
#include <esp_random.h>
#include <soc/soc_memory_layout.h>
#include <lwip/sockets.h>
#include <lwip/netdb.h>
#include <sys/time.h>
#include <unistd.h>
#include <new>
#include "Settings.h"
#include "Tunnel.h"

extern "C" {
struct wg_workspace *wg_work=nullptr;
uint32_t wireguard_sys_now() {return millis();}
void wireguard_random_bytes(void *p,size_t n) {esp_fill_random(p,n);}
bool wireguard_is_under_load() {return false;}
void wireguard_tai64n_now(uint8_t *p) {
    timeval tv{};
    gettimeofday(&tv,nullptr);
    uint64_t t=uint64_t(tv.tv_sec)+0x400000000000000aULL;
    uint32_t ns=uint32_t(tv.tv_usec)*1000;
    U64TO8_BIG(p,t);
    U32TO8_BIG(p+8,ns);
}
}

namespace proof {
Tunnel *Tunnel::self=nullptr;
static Tunnel tunnel{};
static constexpr unsigned internal=MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT;
static constexpr unsigned external=MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT;

struct Session {
    Protocol protocol;
    wg_workspace work;
    Buffers packets;
    alignas(4) uint8_t wire[maxPacket+1];
};
static Session *session;
static Settings *cfg;
static int fd=-1;
static unsigned live,peak,allocs,frees,failed,tx,rx,auth,invalid;
static bool safeToFree=true;
static char requestId[9]="00000000";
static void outcome(const char *step,const char *value) {
    Serial.printf("WG01 %s %s %s\n",requestId,step,value);
}

template<class T> static T *reserve() {
    auto *p=static_cast<uint8_t*>(heap_caps_malloc(sizeof(T),external));
    if(!p || !esp_ptr_external_ram(p) || !esp_ptr_external_ram(p+sizeof(T)-1)) {
        if(p) heap_caps_free(p);
        ++failed;
        return nullptr;
    }
    live+=sizeof(T);
    if(live>peak) peak=live;
    ++allocs;
    return new(p) T{};
}
template<class T> static void release(T *&p) {
    if(!p) return;
    p->~T();
    crypto_zero(p,sizeof(T));
    heap_caps_free(p);
    p=nullptr;
    live-=sizeof(T);
    ++frees;
}
static void sample(const char *phase) {
    Serial.printf("[WG MEM] %s free=%u largest=%u min=%u ps_free=%u stack=%u\n",
        phase,unsigned(heap_caps_get_free_size(internal)),unsigned(heap_caps_get_largest_free_block(internal)),
        unsigned(heap_caps_get_minimum_free_size(internal)),unsigned(heap_caps_get_free_size(external)),
        unsigned(uxTaskGetStackHighWaterMark(nullptr)));
    Serial.printf("[WG OWN] internal_heap=0 ps=%u peak=%u alloc=%u free=%u fail=%u control_static=%u udp_tx=%u udp_rx=%u authenticated_rx=%u invalid=%u drops=%u\n",
        live,peak,allocs,frees,failed,unsigned(sizeof(tunnel)),tx,rx,auth,invalid,tunnel.drops.load());
}
static bool join() {
    WiFi.persistent(false);
    WiFi.setAutoReconnect(false);
    if(!WiFi.mode(WIFI_STA)) return false;
    WiFi.setSleep(true);
    WiFi.begin(cfg->ssid,cfg->password);
    uint32_t start=millis();
    while(WiFi.status()!=WL_CONNECTED && millis()-start<25000) delay(100);
    if(WiFi.status()!=WL_CONNECTED) {Serial.println("[WG] Wi-Fi failed");return false;}
    uint32_t a=WiFi.localIP(), m=WiFi.subnetMask(), local;
    memcpy(&local,cfg->local,4);
    if((a&m)==(local&m)) {Serial.println("[WG] conflicting tunnel address");return false;}
    Serial.printf("[WG] Wi-Fi up rssi=%d\n",int(WiFi.RSSI()));
    configTime(0,0,"time.cloudflare.com","pool.ntp.org");
    start=millis();
    while(time(nullptr)<1704067200 && millis()-start<20000) delay(100);
    if(time(nullptr)<1704067200) {Serial.println("[WG] clock unavailable");return false;}
    addrinfo hints{},*list=nullptr;
    hints.ai_family=AF_INET;hints.ai_socktype=SOCK_DGRAM;
    if(getaddrinfo(cfg->endpoint,nullptr,&hints,&list) || !list) {
        Serial.println("[WG] endpoint DNS failed");return false;
    }
    auto addr=*reinterpret_cast<sockaddr_in*>(list->ai_addr);
    freeaddrinfo(list);
    addr.sin_port=htons(cfg->remotePort());
    if(!addr.sin_addr.s_addr || addr.sin_addr.s_addr==local) return false;
    fd=::socket(AF_INET,SOCK_DGRAM,IPPROTO_UDP);
    if(fd<0 || ::connect(fd,reinterpret_cast<sockaddr*>(&addr),sizeof(addr))<0) {
        Serial.println("[WG] UDP setup failed");return false;
    }
    return true;
}
static bool transmit(const void *data,unsigned n) {
    if(!n || ::send(fd,data,n,MSG_DONTWAIT)!=int(n)) return false;
    tx+=n;
    return true;
}
static int receive() {
    int n=::recv(fd,session->wire,sizeof(session->wire),MSG_DONTWAIT);
    if(n>0) rx+=unsigned(n);
    return n;
}
static bool handshake() {
    sample("pre-handshake");
    uint32_t start=millis();
    auto& proto=session->protocol;
    auto *packet=session->wire;
    for(unsigned i=1;i<=3 && WiFi.status()==WL_CONNECTED;++i) {
        uint32_t sent=millis();
        auto *msg=reinterpret_cast<message_handshake_initiation*>(packet);
        if(!proto.begin(*msg) || !transmit(msg,sizeof(*msg))) break;
        const unsigned timeout=5100+(esp_random()%200);
        while(millis()-sent<timeout && WiFi.status()==WL_CONNECTED) {
            int n=receive();
            if(n>0 && proto.accept(packet,n)) {
                auth+=unsigned(n);
                Serial.printf("[WG] handshake=authenticated attempts=%u elapsed_ms=%u\n",i,unsigned(millis()-start));
                outcome("HANDSHAKE","OK");
                sample("post-handshake");
                return transmit(packet,proto.seal(packet,0));
            }
            delay(2);
        }
    }
    Serial.printf("[WG] handshake=failed elapsed_ms=%u\n",unsigned(millis()-start));
    outcome("HANDSHAKE","FAILED");
    sample("post-handshake");
    return false;
}

static void flushTx() {
    auto& t=tunnel;
    for(int i=0;i<3;++i) {
        unsigned r=t.take.load();
        if(r==t.put.load()) return;
        Tx &slot=t.ram->tx[r%3];
        unsigned n=session->protocol.seal(slot.bytes,slot.length);
        if(!transmit(slot.bytes,n)) ++t.drops;
        t.take.store(r+1);
    }
}
static bool transfer(unsigned keep) {
    sample("pre-http");
    auto& t=tunnel;
    t.state.store(Tunnel::Running);
    uint32_t start=millis();
    if(tcpip_try_callback(Tunnel::launch,nullptr)!=ERR_OK) return false;
    safeToFree=false;
    unsigned lastTx=start, sent=tx;
    while(t.state.load()==Tunnel::Running && WiFi.status()==WL_CONNECTED && millis()-start<20000) {
        flushTx();
        if(sent!=tx) {lastTx=millis();sent=tx;}
        if(keep && millis()-lastTx>=keep*1000u) {
            if(!transmit(session->wire,session->protocol.seal(session->wire,0))) ++t.drops;
            lastTx=millis();
        }
        for(int i=0;i<4;++i) {
            int n=receive();
            if(n<=0) break;
            if(t.inject(session->protocol,session->wire,unsigned(n))) auth+=unsigned(n);
            else ++invalid;
        }
        delay(1);
    }
    flushTx();
    bool complete=t.state.load()==Tunnel::Complete;
    // Same FIFO as tcpip_input. No more packets submitted after this point.
    uint32_t wait=millis();
    while(tcpip_try_callback(Tunnel::teardown,nullptr)!=ERR_OK) {
        if(millis()-wait>3000) return false;
        delay(10);
    }
    while(t.state.load()!=Tunnel::Removed) {
        if(millis()-wait>3000) return false;
        delay(1);
    }
    for(auto &b:t.busy) if(b.load()) return false;
    safeToFree=true;
    const auto &r=t.ram->reply;
    bool ok=complete && r.ok() && auth>sizeof(message_handshake_response) && t.put.load();
    Serial.printf("[WG HTTP] via=wg0 status=%u bytes=%u expected=%u elapsed_ms=%u result=%s\n",
        r.code,r.body,r.length,unsigned(millis()-start),ok?"PASS":"FAIL");
    sample("post-http");
    return ok;
}
static bool run() {
    cfg=reserve<Settings>();
    if(!cfg || !loadSettings(*cfg)) {outcome("PROFILE","MISSING");return false;}
    if(!join()) {outcome("NETWORK","FAILED");return false;}
    sample("pre-init");
    session=reserve<Session>();
    if(!session) return false;
    wg_work=&session->work;
    Tunnel::self=&tunnel;
    tunnel.ram=&session->packets;
    memcpy(tunnel.ram->local,cfg->local,4);
    tunnel.ram->prefix=cfg->prefix;
    const unsigned keep=cfg->interval();
    const bool ready=session->protocol.init(cfg->priv,cfg->pub,cfg->psk);
    release(cfg);
    Serial.printf("[WG] protocol=%u crypto=%u packet_storage=%u wire=%u\n",
        unsigned(sizeof(Protocol)),unsigned(sizeof(wg_workspace)),unsigned(sizeof(Buffers)),unsigned(sizeof(session->wire)));
    sample("post-init");
    if(!ready) {outcome("INIT","FAILED");return false;}
    if(!handshake()) return false;
    const bool passed=transfer(keep);
    outcome("HTTP",passed?"OK":"FAILED");
    return passed;
}
static void execute() {
    if(!safeToFree) {outcome("DONE","RESET_REQUIRED");return;}
    tunnel.put.store(0);tunnel.take.store(0);tunnel.drops.store(0);
    tx=rx=auth=invalid=0;
    sample("boot");
    bool ok=run();
    if(fd>=0) {::close(fd);fd=-1;}
    release(cfg);
    if(session) {
        crypto_zero(&session->protocol,sizeof(Protocol));
        crypto_zero(wg_work,sizeof(*wg_work));
        crypto_zero(session->wire,sizeof(session->wire));
        wg_work=nullptr;
        if(safeToFree) {release(session);tunnel.ram=nullptr;}
        else Serial.println("[WG] incomplete lwIP cleanup, retaining packet storage until reset");
    }
    sample("cleanup");
    if(WiFi.getMode()!=WIFI_OFF) WiFi.disconnect(true,false);
    outcome("DONE",ok?"PASS":"FAILED");
}

// No USB input is echoed. One outstanding chunk. On error abandon the
// uncommitted transfer and require a new header, never an implicit retry.
struct Upload {
    uint8_t data[wifiBytes+limit+1];
    Settings parsed;
    wg_workspace tmp;
    uint8_t derived[32],dh[32];
    const char *validate(unsigned n) {
        const char *why=parsed.parse(data,n);
        if(why) return why;
        wg_work=&tmp;
        bool ok=wireguard_x25519(derived,parsed.priv,X25519_BASE_POINT)==0 &&
            !crypto_equal(derived,parsed.pub,32) &&
            wireguard_x25519(dh,parsed.priv,parsed.pub)==0;
        wg_work=nullptr;
        return ok?nullptr:"Invalid peer or self key";
    }
};
static bool importProfile(unsigned n,uint32_t expected) {
    if(!safeToFree || n<=wifiBytes || n>wifiBytes+limit) {outcome("ERROR","SIZE_OR_BUSY");return false;}
    Upload *u=reserve<Upload>();
    if(!u) {outcome("ERROR","NO_PSRAM");return false;}
    uint32_t start=millis();
    unsigned pos=0;
    while(pos<n) {
        Serial.printf("WG01 %s ACK %u\n",requestId,pos);
        uint32_t chunk=millis();
        unsigned end=pos+128;
        if(end>n) end=n;
        while(pos<end && millis()-chunk<4000 && millis()-start<20000) {
            int c=Serial.read();
            if(c<0) delay(1); else u->data[pos++]=uint8_t(c);
        }
        if(pos!=end) break;
    }
    const char *why=pos!=n?"TIMEOUT":crc(u->data,n)!=expected?"CRC":u->validate(n);
    if(!why) {
        uint32_t saved=crc(&u->parsed,sizeof(u->parsed));
        if(!save(&u->parsed) || !loadSettings(u->parsed) || crc(&u->parsed,sizeof(u->parsed))!=saved)
            why="NVS_WRITE_OR_READBACK";
    }
    release(u);
    if(why) {outcome("ERROR",why);return false;}
    outcome("PROFILE","SAVED");
    return true;
}
static bool automatic=false;
static uint32_t started;
static void command(char *line) {
    char id[9]={}, op[9]={}, count[6]={}, sum[9]={},extra;
    int k=sscanf(line,"WG01 %8[0123456789ABCDEF] %8[A-Z] %5[0123456789] %8[0123456789ABCDEF] %c",
                 id,op,count,sum,&extra);
    if(k<2 || strlen(id)!=8 || strncmp(line,"WG01 ",5) || line[13]!=' ' ||
       (k==2 && strcmp(line+14,op)) ||
       (k==4 && (strlen(line)!=14+strlen(op)+1+strlen(count)+1+8))) return;
    memcpy(requestId,id,9);
    if(k==2 && !strcmp(op,"HELLO")) {
        started=millis();
        outcome("READY","1");
    } else if(k==2 && !strcmp(op,"DELETE")) {
        automatic=false;
        outcome("PROFILE",save(nullptr)?"DELETED":"NVS_ERROR");
    } else if(k==2 && !strcmp(op,"TEST")) {
        automatic=false;
        execute();
    } else if(k==4 && !strcmp(op,"PUT") && strlen(sum)==8) {
        automatic=false;
        if(importProfile(unsigned(strtoul(count,nullptr,10)),uint32_t(strtoul(sum,nullptr,16)))) execute();
    } else outcome("ERROR","HEADER");
}
static void service() {
    static char line[56];
    static unsigned used;
    static bool discard;
    static uint32_t last;
    if((used || discard) && millis()-last>1500) {
        crypto_zero(line,sizeof(line));used=0;discard=false;
    }
    for(int i=0;i<64 && Serial.available();++i) {
        last=millis();
        int c=Serial.read();
        if(c=='\n') {
            if(!discard && used) {line[used]=0;command(line);}
            crypto_zero(line,sizeof(line));used=0;discard=false;
        } else if(c!='\r') {
            if(c<32 || c>126 || used>=sizeof(line)-1) discard=true;
            else if(!discard) line[used++]=char(c);
        }
    }
    if(automatic && !used && millis()-started>7000) {
        automatic=false;execute();
    }
}
}
void setup() {
    Serial.begin(115200);
    delay(300);
    Serial.println("AWC Core2 WG.01 | USB ready | one peer | no audio");
    proof::started=millis();
    proof::automatic=true;
}
void loop() {proof::service();delay(5);}
