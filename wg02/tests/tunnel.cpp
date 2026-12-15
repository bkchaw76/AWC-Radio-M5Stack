// Only emulate the lwIP boundary. Run the actual output and link callbacks.
#include "Protocol.h"
#include "SongHint.h"
#include <cassert>
#include <cstdio>
#include <atomic>
using err_t=int;
enum { ERR_OK=0,ERR_MEM=-1,ERR_RTE=-2,NETIF_NAMESIZE=6,PBUF_RAW=0,PBUF_REF=1 };
struct ip4_addr_t {uint32_t addr;};
struct pbuf {unsigned tot_len;uint8_t* data;};
struct pbuf_custom {pbuf p;void (*custom_free_function)(pbuf*);};
struct netif {
    char name[2];unsigned mtu,flags;
    err_t (*output)(netif*,pbuf*,const ip4_addr_t*);
    ip4_addr_t address;bool up,link;
};
static unsigned pbuf_copy_partial(pbuf* p,void* out,unsigned n,unsigned offset) {
    memcpy(out,p->data+offset,n);return n;
}
static void ip4_addr_set_zero(ip4_addr_t* a) {a->addr=0;}
#define IP4_ADDR(p,a,b,c,d) ((p)->addr=0xffffffffu)
inline int tcpip_input(pbuf*,netif*) {return ERR_OK;}
inline netif* netif_add(netif* n,ip4_addr_t*,ip4_addr_t*,ip4_addr_t*,void*,err_t (*init)(netif*),int (*)(pbuf*,netif*)) {
    init(n);return n;
}
inline unsigned netif_get_index(netif*) {return 1;}
inline void netif_index_to_name(unsigned,char* out) {strcpy(out,"wg0");}
inline void netif_set_link_down(netif* n){n->link=false;}
inline void netif_set_link_up(netif* n){n->link=true;}
inline void netif_set_down(netif* n){n->up=false;}
inline void netif_set_up(netif* n){n->up=true;}
inline void netif_set_ipaddr(netif* n,ip4_addr_t* ip){n->address=*ip;}
inline int tcpip_try_callback(void (*fn)(void*),void* arg){fn(arg);return ERR_OK;}
inline pbuf* pbuf_alloced_custom(int,int,int,pbuf_custom* c,void*,int){return &c->p;}
inline void pbuf_free(pbuf* p){reinterpret_cast<pbuf_custom*>(p)->custom_free_function(p);}
#include "Tunnel.h"
proof::Tunnel *proof::Tunnel::self=nullptr;

int main() {
    using namespace proof;
    static Tunnel t{};
    static Buffers pool{};
    Tunnel::self=&t;t.ram=&pool;
    uint8_t packet[40]={0x45,0,0,40,0,0,0,0,64,6,0,0,10,0,0,1,192,168,8,8};
    memcpy(pool.local,packet+12,4);pool.prefix=24;
    ip4_addr_t server;
    memcpy(&server.addr,packet+16,4);
    pbuf p{40,packet};
    Tunnel::launch(nullptr);
    for(unsigned id=1;id<=100;++id) {
        packet[33]=0x11;
        for(int i=0;i<10;++i) assert(Tunnel::output(nullptr,&p,&server)==ERR_RTE);
        assert(t.rejectedFin==id*10);
        packet[33]=0x10;
        assert(t.rejected==id*10 && !t.drops && !t.iface.up && !t.iface.address.addr);
        t.active=id;t.serviceLink();
        assert(t.bound==id && t.iface.up && t.iface.link && t.iface.address.addr);
        for(unsigned i=0;i<Buffers::txSlots;++i) assert(Tunnel::output(nullptr,&p,&server)==ERR_OK);
        assert(Tunnel::output(nullptr,&p,&server)==ERR_MEM && t.txFull==id && !t.drops);
        t.take.store(t.put.load());
        t.serviceLink();assert(t.bound==id);
        t.bindings=1;t.active=0;t.serviceLink();assert(t.bound==id);
        t.bindings=0;t.serviceLink();assert(!t.bound && !t.iface.link && !t.pending);
    }
    // Only server-bound UDP gets in. Saturated UDP cannot take TCP's queue.
    t.active=101;t.serviceLink();
    packet[9]=17;packet[22]=0x1f;packet[23]=0x99;
    packet[24]=0;packet[25]=20;
    assert(Tunnel::output(nullptr,&p,&server)==ERR_OK);
    assert(Tunnel::output(nullptr,&p,&server)==ERR_OK);
    assert(Tunnel::output(nullptr,&p,&server)==ERR_MEM && t.udpPressure==1);
    packet[9]=6;
    assert(Tunnel::output(nullptr,&p,&server)==ERR_OK);
    t.take.store(t.put.load());packet[9]=17;packet[23]=0x98;
    assert(Tunnel::output(nullptr,&p,&server)==ERR_RTE);
    packet[23]=0x99;
    uint8_t full[28+121]={};
    memcpy(full,packet,28);
    full[3]=sizeof(full);full[25]=sizeof(full)-20;
    char text[113]={};memset(text,'x',112);
    wg03::SongHint h;
    assert(h.select(true,text,text));
    h.subscribed(0);
    pbuf hint{sizeof(full),full};
    for(unsigned i=1;i<=2;++i) {
        assert(h.field(full+28,55,i*100,false)==121);
        assert(Tunnel::output(nullptr,&hint,&server)==ERR_OK);
        t.take.store(t.put.load());
    }
    puts("PASS both maximum Singapore fields through the WireGuard output callback");
    packet[19]=9;
    assert(Tunnel::output(nullptr,&p,&server)==ERR_RTE);
    puts("PASS port and peer restrictions, TCP queue reserve");
    puts("PASS 100 tunnel cycles, rejected lwIP output, bounded TX, retained rekey link, deferred address withdrawal");
}
