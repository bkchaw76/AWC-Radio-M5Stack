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
#include "../RadioActivity.h"
#include "Tunnel.h"
#include "Manager.h"
#include <lwip/dns.h>
#include <Preferences.h>
#include <freertos/queue.h>
#include <fcntl.h>
#include <errno.h>

extern "C" int __real_lwip_connect(int,const struct sockaddr*,socklen_t);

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

template<class T> static T *reserve() {
    auto *p=static_cast<uint8_t*>(heap_caps_malloc(sizeof(T),external));
    if(!p || !esp_ptr_external_ram(p) || !esp_ptr_external_ram(p+sizeof(T)-1)) {
        if(p) heap_caps_free(p);
        return nullptr;
    }
    return new(p) T{};
}
} // proof

namespace wg02 {
using namespace proof;
static std::atomic<unsigned> epoch{1}, preferred{1}, savedError{0}, homeLan{0};
static std::atomic<unsigned> socketOpens{0},socketCloses{0},pumpGap{0};
static std::atomic<unsigned> sent{0}, received{0}, watermark{0}, exchanges{0};
static std::atomic<Route> route{Idle};
static std::atomic<Status> state{Disconnected};
static bool workerStarted=false,profile=false;
static std::atomic<unsigned> associating{0}, missedLogs{0};
// Producers enqueue literals and numbers only. No UART waits on the GUI,
// decoder, Wi-Fi event callbacks or TCP/IP thread.
struct Event {const char *name,*result; uint32_t elapsed; unsigned code;};
static StaticQueue_t events;
static uint8_t storage[16*sizeof(Event)];
static QueueHandle_t messages;
void stage(const char* name,const char* result,uint32_t milliseconds,unsigned code) {
    if(!strcmp(name,"handshake"))radioHealth::mark(radioHealth::Handshake);
    Event e{name,result,milliseconds,code};
    if(!messages || xQueueSend(messages,&e,0)!=pdTRUE) ++missedLogs;
}
void joining(bool active) {associating.store(active);}
static void drainEvent() {
    Event e{};
    if(Serial.availableForWrite()>=100 && xQueueReceive(messages,&e,0)==pdTRUE)
        Serial.printf("[WG PREP] stage=%s result=%s ms=%u code=%u\n",e.name,e.result,
                      unsigned(e.elapsed),e.code);
}

static void invalidate() {
    ++epoch;
    tunnel.active.store(0);
    state.store(Disconnected);
}
static void choose(Route next) {
    const Route previous=route.exchange(next);
    if(previous!=next && !(needsTunnel(previous,homeLan.load()) && needsTunnel(next,homeLan.load())))
        invalidate();
}
bool enabled() {return preferred.load()!=0;}
bool saveFailed() {return savedError.load()!=0;}
bool isLan() {return homeLan.load()!=0;}
bool canTry() {return workerStarted && session && profile && enabled();}
static bool live(unsigned id) {
    return liveEpoch(id,epoch.load(),needsTunnel(route.load(),isLan())?Remote:Idle,enabled());
}
bool streamCurrent(unsigned id) {
    return live(id) && currentLink(tunnel.active.load(),tunnel.bound.load(),id);
}
unsigned connectedGeneration() {
    unsigned id=tunnel.active.load();
    return streamCurrent(id)?id:0;
}
Status status() {
    if(!enabled()) return Disabled;
    if(associating.load() && canTry()) return Connecting; // includes the DHCP wait
    if(!needsTunnel(route.load(),isLan()) || !canTry() || WiFi.status()!=WL_CONNECTED) return Disconnected;
    return connectedGeneration()?Connected:state.load();
}
Stats stats() {
    auto r=route.load();
    return {sent.load(),received.load(),tunnel.drops.load(),watermark.load(),exchanges.load(),
        tunnel.invalid.load(),tunnel.replayed.load(),missedLogs.load(),
        tunnel.rejected.load(),tunnel.rejectedFin.load(),tunnel.stale.load(),tunnel.txFull.load(),tunnel.rxFull.load(),
        tunnel.inputFail.load(),tunnel.sendFail.load(),tunnel.refused.load(),tunnel.rxBusy.load(),
        tunnel.rxPeak.exchange(0),tunnel.txPeak.exchange(0),pumpGap.exchange(0),socketOpens.load(),socketCloses.load(),tunnel.udpPressure.load(),
        r==Public?"WiFi-public":r==Lan?"LAN":r==Remote?(enabled()?"WG":"blocked"):"idle"};
}
static bool persist(bool on) {
    Preferences p;
    if(!p.begin("wg02",false)) return false;
    bool ok=p.putBool("enabled",on)==1;
    p.end();
    return ok;
}
void toggle() {
    bool on=!enabled();
    savedError.store(0);
    preferred.store(on);
    // No stream reset, netif change or socket close on the GUI task.
    invalidate();
    if(!workerStarted) savedError.store(!persist(on)); // local-only fallback
}
void releaseRoute() {choose(Idle);}
void useTunnel() {homeLan.store(0);choose(Remote);}
void network() {
    auto ip=WiFi.localIP();
    homeLan.store(homeCandidate(ntohl(uint32_t(ip))));
    String ssid=WiFi.SSID();
    for(unsigned i=0;i<ssid.length();++i)
        if(uint8_t(ssid[i])<32 || uint8_t(ssid[i])==127) ssid.setCharAt(i,'?');
    Serial.printf("[WG] ssid=%s ip=%s RSSI=%d route=%s\n",ssid.c_str(),ip.toString().c_str(),
                  int(WiFi.RSSI()),isLan()?"LAN probe":"remote");
    choose(selectRoute(false,isLan()));
}
bool selectStream(bool internet) {
    Route r=selectRoute(internet,isLan());
    choose(r);
    return ready(r,enabled(),connectedGeneration()!=0);
}
bool fallback(char* ssid,char* key) {
    if(!profile) return false;
    strlcpy(ssid,cfg->ssid,33);
    strlcpy(key,cfg->password,65);
    return true;
}

// DNS runs on the TCP/IP thread. A late answer can never activate another session.
static std::atomic<unsigned> answerId{0},address{0};
static void answer(const char*,const ip_addr_t* ip,void* arg) {
    unsigned id=uintptr_t(arg);
    if(!live(id)) return;
    address.store(ip && IP_IS_V4(ip)?ip4_addr_get_u32(ip_2_ip4(ip)):0);
    answerId.store(id);
}
static void resolve(void* arg) {
    if(!live(uintptr_t(arg))) return;
    ip_addr_t ip{};
    err_t e=dns_gethostbyname_addrtype(cfg->endpoint,&ip,answer,arg,LWIP_DNS_ADDRTYPE_IPV4);
    if(e!=ERR_INPROGRESS) answer(nullptr,e==ERR_OK?&ip:nullptr,arg);
}
static const char* openSocket() {
    sockaddr_in addr{};
    addr.sin_family=AF_INET;
    addr.sin_port=htons(cfg->remotePort());
    addr.sin_addr.s_addr=address.load();
    uint32_t local;
    memcpy(&local,cfg->local,4);
    uint32_t mask=WiFi.subnetMask();
    if(!addr.sin_addr.s_addr || addr.sin_addr.s_addr==local || !mask ||
       ((local^uint32_t(WiFi.localIP()))&mask)==0) return "address-conflict";
    fd=::socket(AF_INET,SOCK_DGRAM,IPPROTO_UDP);
    if(fd<0) return "socket-failed";
    ++socketOpens;
    if(::fcntl(fd,F_SETFL,O_NONBLOCK) ||
       __real_lwip_connect(fd,reinterpret_cast<sockaddr*>(&addr),sizeof(addr))) return "udp-connect-failed";
    if(!session->protocol.init(cfg->priv,cfg->pub,cfg->psk)) {errno=0;return "key-init-failed";}
    return nullptr;
}
static bool transmit(unsigned id,const uint8_t *bytes,unsigned n) {
    if(!live(id)) {++tunnel.stale;return false;}
    if(!n || ::send(fd,bytes,n,MSG_DONTWAIT)!=int(n)) {
        ++tunnel.sendFail;++tunnel.drops;
        return false;
    }
    sent+=n;
    return true;
}
struct Pump {
    unsigned id=0, attempts=0;
    uint32_t retry=0, next=0, lastTx=0, lastRx=0, stackAt=0;
    bool submitted=false, clockStarted=false, clockDone=false, lookup=false;
    Backoff recovery;
    uint32_t prep=0, handshakeAt=0;
    unsigned fail(uint32_t now,const char* name,const char* reason,uint32_t start,unsigned code=0) {
        stage(name,reason,now-start,code);
        unsigned wait=recovery.take();
        stage("retry","backoff-ms",wait);
        stop(now,wait);
        return 30;
    }
    void stop(uint32_t now,unsigned wait) {
        tunnel.active.store(0);
        state.store(Disconnected);
        if(fd>=0) {::close(fd);fd=-1;++socketCloses;}
        if(session && id) {
            crypto_zero(&session->protocol,sizeof(session->protocol));
            crypto_zero(&session->work,sizeof(session->work));
            crypto_zero(session->wire,sizeof(session->wire));
        }
        // Packet slots live for the lifetime of the interface, including
        // RX pbufs still held by lwIP. Old TX slots carry a generation.
        const unsigned end=tunnel.put.load();
        tunnel.stale+=end-tunnel.take.load();
        tunnel.take.store(end);
        clockStarted=clockDone=lookup=false;
        if(!wait) recovery.reset();
        attempts=id=0;retry=now+wait;
    }
    unsigned tick(uint32_t now) {
        if(!session || !live(epoch.load()) || WiFi.status()!=WL_CONNECTED || !uint32_t(WiFi.localIP())) {
            if(id) {
                if(live(id)) stage("wifi","link-lost",now-prep);
                stop(now,0);
            }
            recovery.reset();
            retry=now;
            return 30;
        }
        if(id && !live(id)) {stop(now,0);return 1;} // rapid OFF/ON
        if(!id) {
            if(tunnel.bound.load() || tunnel.pending.load()) return 2;
            if(!due(now,retry)) return 30;
            id=++epoch;
            state.store(Connecting);
            next=prep=now;
        }
        if(now-stackAt>2000) {stackAt=now;watermark.store(uxTaskGetStackHighWaterMark(nullptr));}
        if(!submitted) { // register once, never replace the default interface
            if(!live(id)) return 1;
            if(now-prep>=3000) return fail(now,"netif","queue-timeout",prep);
            submitted=tcpip_try_callback(Tunnel::launch,nullptr)==ERR_OK;
            return 10;
        }
        if(tunnel.added.load()!=1) {
            if(tunnel.added.load()==2) {
                submitted=false;tunnel.added.store(0);
                return fail(now,"netif","registration-failed",prep);
            }
            return 30;
        }
        if(fd<0) {
            if(!clockDone) {
                if(!clockReady(time(nullptr))) {
                    if(!clockStarted) {
                        stage("ntp","start",0);
                        configTime(0,0,"time.cloudflare.com","pool.ntp.org");
                        clockStarted=true;next=now;
                    }
                    if(now-next>=12000) return fail(now,"ntp","timeout",next);
                    return 50;
                }
                stage("ntp",clockStarted?"synchronized":"valid-clock-skip",clockStarted?now-next:0);
                clockDone=true;next=now;
                stage("endpoint-dns","start",0);
            }
            if(!lookup) {
                if(now-next>=3000) return fail(now,"endpoint-dns","queue-timeout",next);
                lookup=tcpip_try_callback(resolve,reinterpret_cast<void*>(uintptr_t(id)))==ERR_OK;
                return 10;
            }
            if(answerId.load()!=id) {
                if(now-next>=10000) return fail(now,"endpoint-dns","timeout",next);
                return 10;
            }
            if(!address.load()) return fail(now,"endpoint-dns","no-ipv4-answer",next);
            stage("endpoint-dns","ok",now-next);
            errno=0;
            if(const char* problem=openSocket()) return fail(millis(),"udp",problem,now,unsigned(errno));
            stage("udp","ready",millis()-now);
            next=now;
        }
        auto& proto=session->protocol;
        auto& key=proto.peer().curr_keypair;
        auto& old=proto.peer().prev_keypair;
        if(old.valid && wireguard_expired(old.keypair_millis,REJECT_AFTER_TIME)) keypair_destroy(&old);
        if(key.valid && wireguard_expired(key.keypair_millis,REJECT_AFTER_TIME)) {
            stop(now,0);return 1;
        }
        auto *data=session->wire;
        for(unsigned i=0;i<6 && live(id);++i) {
            int n=::recv(fd,data,sizeof(session->wire),MSG_DONTWAIT);
            if(n<=0) break;
            received+=unsigned(n);
            if(unsigned(n)>maxPacket) {++tunnel.invalid;continue;}
            if(data[0]==MESSAGE_TRANSPORT_DATA && key.valid) {
                if(tunnel.inject(proto,data,n)) lastRx=now;
            } else if(proto.accept(data,n) && live(id)) {
                stage("handshake","authenticated",millis()-handshakeAt,attempts); // retries included
                recovery.reset();
                ++exchanges;attempts=0;
                lastRx=lastTx=millis();
                // Publish only after confirmation has reached the UDP socket.
                // A rekey retains its interface, TCP socket and admission token.
                if(!transmit(id,data,proto.seal(data,0)) && !tunnel.active.load())
                    return fail(millis(),"handshake","confirmation-send-failed",handshakeAt);
                if(!live(id)) return 1;
                tunnel.active.store(id);
                state.store(Connecting); // Connected is derived from the authenticated epoch.
                return 1;
            } else if(wireguard_get_message_type(data,n)!=MESSAGE_COOKIE_REPLY) ++tunnel.invalid;
        }
        if(!live(id)) return 1;
        if(key.valid) {
            for(unsigned burst=0;burst<3;++burst) {
                unsigned r=tunnel.take.load();
                if(r==tunnel.put.load()) break;
                auto &slot=tunnel.ram->tx[r%Buffers::txSlots];
                if(slot.generation==id) {
                    unsigned n=proto.seal(slot.bytes,slot.length);
                    if(transmit(id,slot.bytes,n)) lastTx=now;
                } else ++tunnel.stale;
                tunnel.take.store(r+1);
            }
            if(cfg->interval() && now-lastTx>=cfg->interval()*1000u) {
                transmit(id,data,proto.seal(data,0));
                lastTx=now;
            }
            if(!refresh(now,key.keypair_millis,lastRx)) return 2;
        }
        if(due(now,next)) {
            if(attempts>=4 && (!key.valid || now-lastRx>=15000)) {
                return fail(now,"handshake","no-authenticated-reply",handshakeAt,attempts);
            }
            auto* hello=reinterpret_cast<message_handshake_initiation*>(data);
            if(!attempts) {
                handshakeAt=now;
                stage("handshake",key.valid?"rekey":"start",0);
            }
            if(!proto.begin(*hello)) stage("handshake","init-failed",millis()-now);
            else if(!transmit(id,data,sizeof(*hello))) stage("handshake","send-failed",millis()-now,unsigned(errno));
            ++attempts;next=millis()+5000+(esp_random()%334);
        }
        return key.valid?2:5;
    }
};
static void service(void*) {
    Pump pump;
    unsigned last=preferred.load();
    uint32_t previous=0;
    for(;;) {
        uint32_t now=millis();
        if(pump.id && previous) Tunnel::peak(pumpGap,now-previous);
        previous=pump.id?now:0;
        unsigned ms=pump.tick(now);
        tunnel.serviceLink();
        unsigned wanted=preferred.load();
        if(wanted!=last) {savedError.store(!persist(wanted!=0));last=wanted;}
        if(uxQueueMessagesWaiting(messages)) drainEvent();
        delay(ms);
    }
}
void begin() {
    Preferences p;
    if(p.begin("wg02",true)) {preferred.store(p.getBool("enabled",true));p.end();}
    messages=xQueueCreateStatic(16,sizeof(Event),storage,&events);
    cfg=reserve<Settings>();
    profile=cfg && loadSettings(*cfg);
    if(profile) session=reserve<Session>();
    if(session) {
        wg_work=&session->work;
        tunnel.ram=&session->packets;
        tunnel.ram->prefix=cfg->prefix;
        memcpy(tunnel.ram->local,cfg->local,4);
        Tunnel::self=&tunnel;
    }
    workerStarted=messages && xTaskCreatePinnedToCore(service,"wg-pump",6144,nullptr,1,nullptr,0)==pdPASS;
    Serial.printf("[WG] profile=%u worker=%u PSRAM=%u enabled=%u\n",unsigned(profile),
        unsigned(workerStarted),unsigned(session?sizeof(Session):0),unsigned(enabled()));
}

// Keep address withdrawal out of the narrow bind/connect gap. lwIP owns
// the socket thereafter. Off and retry invalidate the epoch immediately.
static int bindHome(int s,const sockaddr* addr,socklen_t n,unsigned id) {
    struct Guard {
        Guard(){++tunnel.bindings;}
        ~Guard(){--tunnel.bindings;}
    } guard;
    if(!streamCurrent(id)) {errno=ENETUNREACH;return -1;}
    struct ifreq device{};
    strlcpy(device.ifr_name,tunnel.name,sizeof(device.ifr_name));
    sockaddr_in src{};
    src.sin_family=AF_INET;
    memcpy(&src.sin_addr.s_addr,cfg->local,4);
    if(lwip_setsockopt(s,SOL_SOCKET,SO_BINDTODEVICE,&device,sizeof(device)) ||
       lwip_bind(s,reinterpret_cast<const sockaddr*>(&src),sizeof(src))) return -1;
    if(!streamCurrent(id)) {errno=ENETUNREACH;return -1;}
    return __real_lwip_connect(s,addr,n);
}
bool verifyRemote(int s,unsigned id) {
    sockaddr_in local{},peer{};
    socklen_t len=sizeof(peer);
    if(::getpeername(s,reinterpret_cast<sockaddr*>(&peer),&len) ||
       !radio(ntohl(peer.sin_addr.s_addr),ntohs(peer.sin_port))) return false;
    len=sizeof(local);
    return !::getsockname(s,reinterpret_cast<sockaddr*>(&local),&len) &&
           !memcmp(&local.sin_addr.s_addr,cfg->local,4) && streamCurrent(id);
}
int dialRemote(int socketFd,unsigned id) {
    sockaddr_in dst{};
    dst.sin_family=AF_INET;
    dst.sin_addr.s_addr=htonl(0xc0a80808u);
    dst.sin_port=htons(8088);
    return bindHome(socketFd,reinterpret_cast<const sockaddr*>(&dst),sizeof(dst),id);
}
unsigned metadataPath() {
    const Route r=route.load();
    if(isLan() && (r==Lan || r==Public)) return 1;
    const unsigned id=connectedGeneration();
    return id>1?id:0;
}
bool roomForArtwork() {
    return isLan() || (tunnel.rxBusy.load()<6 && tunnel.put.load()==tunnel.take.load());
}
// Display task owns the only metadata socket. A connected UDP PCB also
// filters replies by source. Verify the actual tuple before any subscription.
int openMetadata(unsigned path,unsigned& port) {
    if(!path || metadataPath()!=path) return -1;
    sockaddr_in dst{},src{},peer{};
    dst.sin_family=AF_INET;
    dst.sin_port=htons(8089);
    dst.sin_addr.s_addr=htonl(0xc0a80808u);
    const int s=::socket(AF_INET,SOCK_DGRAM,IPPROTO_UDP);
    if(s<0) return -1;
    const auto failed=[s](){::close(s);return -1;};
    if(::fcntl(s,F_SETFL,O_NONBLOCK)) return failed();
    const auto* addr=reinterpret_cast<const sockaddr*>(&dst);
    uint32_t expected=0;
    if(path==1) {
        expected=uint32_t(WiFi.localIP());
        if(!homeCandidate(ntohl(expected))) return failed();
        src.sin_family=AF_INET;
        src.sin_addr.s_addr=expected;
        if(lwip_bind(s,reinterpret_cast<const sockaddr*>(&src),sizeof(src)) ||
           __real_lwip_connect(s,addr,sizeof(dst))) return failed();
    } else {
        if(bindHome(s,addr,sizeof(dst),path)) return failed();
        memcpy(&expected,cfg->local,4);
    }
    socklen_t len=sizeof(peer);
    if(::getpeername(s,reinterpret_cast<sockaddr*>(&peer),&len) ||
       peer.sin_addr.s_addr!=dst.sin_addr.s_addr || peer.sin_port!=dst.sin_port) return failed();
    len=sizeof(src);
    if(::getsockname(s,reinterpret_cast<sockaddr*>(&src),&len) ||
       !src.sin_port || src.sin_addr.s_addr!=expected || path!=metadataPath()) return failed();
    port=ntohs(src.sin_port);
    return s;
}
} // wg02

// Catalogue and logos use the same binding. Public HTTP redirects keep the
// station interface and cannot substitute a private address through DNS.
extern "C" int __wrap_lwip_connect(int s,const sockaddr* addr,socklen_t n) {
    using namespace wg02;
    if(addr && n>=sizeof(sockaddr_in) && addr->sa_family==AF_INET) {
        const auto* dst=reinterpret_cast<const sockaddr_in*>(addr);
        const unsigned port=ntohs(dst->sin_port);
        const uint32_t ip=ntohl(dst->sin_addr.s_addr);
        if(ip==0xc0a80808u && port==8089) {errno=EACCES;return -1;} // only openMetadata
        if(radio(ip,port) && route.load()!=Lan) return bindHome(s,addr,n,connectedGeneration());
        if(route.load()==Public && port==80 && !publicAddress(ip)) {errno=EACCES;return -1;}
    }
    return __real_lwip_connect(s,addr,n);
}
