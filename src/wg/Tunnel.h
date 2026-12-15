#pragma once
#include <atomic>
#include <lwip/netif.h>
#include <lwip/tcpip.h>
#include "Protocol.h"


namespace proof {
// One registered interface. Assign its /32 only for an authenticated generation. Socket bindings select it only for the radio service.
// Cross-core flags stay in internal SRAM. No crypto or UART on tcpip_thread.
struct Tx {
    alignas(4) uint8_t bytes[maxPacket];
    unsigned length, generation;
};
struct Rx {
    pbuf_custom buf;
    alignas(4) uint8_t bytes[mtu];
    bool datagram;
};
struct Buffers {
    // A 6-entry socket mailbox, 4 queued out-of-order pbufs and room
    // for a retransmission and an in-flight TCP/IP callback. All in PSRAM.
    static constexpr unsigned txSlots=8,rxSlots=14;
    Tx tx[txSlots];
    Rx rx[rxSlots];
    uint8_t local[4],prefix;
    bool allowed(const uint8_t *ip) const {
        return home(ip) && ((ip[3]^8)>>(32-prefix))==0;
    }
};
struct Tunnel {
    netif iface;
    Buffers *ram;
    char name[NETIF_NAMESIZE]{};
    std::atomic<unsigned> added{0}, active{0}, put{0}, take{0}, drops{0}, invalid{0}, replayed{0};
    std::atomic<unsigned> busy[Buffers::rxSlots]{};
    std::atomic<unsigned> bound{0}, pending{0}, bindings{0};
    std::atomic<unsigned> rejected{0},rejectedFin{0},stale{0},txFull{0},rxFull{0},inputFail{0},sendFail{0},refused{0};
    // Up to two outstanding datagrams leave all twelve original slots for TCP.
    std::atomic<unsigned> udpBusy{0},udpPressure{0};
    std::atomic<unsigned> rxBusy{0},rxPeak{0},txPeak{0};
    static void peak(std::atomic<unsigned>& field,unsigned value) {
        unsigned old=field.load();
        while(value>old && !field.compare_exchange_weak(old,value)) {}
    }
    static Tunnel *self;

    static err_t output(netif*,pbuf *p,const ip4_addr_t *dst) {
        Tunnel &t=*self;
        const unsigned generation=t.active.load();
        // lwIP can retry unsent FIN/data on its slow timer. A revoked
        // output was never accepted into the queue or sent over UDP.
        if(!generation || generation!=t.bound.load()) {
            ++t.rejected;
            // Our inner flow uses IPv4 without options. Inspect only TCP flags.
            uint8_t flags=0;
            if(p->tot_len>=40 && pbuf_copy_partial(p,&flags,1,33)==1 && (flags&1)) ++t.rejectedFin;
            return ERR_RTE;
        }
        if(!t.ram->allowed(reinterpret_cast<const uint8_t*>(&dst->addr)) || p->tot_len>mtu) {
            ++t.refused;return ERR_RTE;
        }
        const unsigned w=t.put.load();
        const unsigned queued=w-t.take.load();
        if(queued>=Buffers::txSlots) {++t.txFull;return ERR_MEM;}
        Tx &slot=t.ram->tx[w%Buffers::txSlots];
        slot.generation=generation;
        slot.length=pbuf_copy_partial(p,slot.bytes+16,p->tot_len,0);
        if(slot.length!=p->tot_len || !inner(slot.bytes+16,slot.length,t.ram->local,false)) {
            ++t.refused;return ERR_RTE;
        }
        if(slot.bytes[16+9]==17 && queued>=2) {++t.udpPressure;return ERR_MEM;}
        peak(t.txPeak,queued+1);
        t.put.store(w+1);
        return ERR_OK;
    }
    static err_t initIf(netif *n) {
        n->name[0]='w';n->name[1]='g';
        n->mtu=mtu;n->flags=0;n->output=output;
        return ERR_OK;
    }
    static void launch(void*) {
        auto &t=*self;
        ip4_addr_t addr,mask,gw;
        ip4_addr_set_zero(&addr);
        IP4_ADDR(&mask,255,255,255,255);
        ip4_addr_set_zero(&gw);
        if(netif_add(&t.iface,&addr,&mask,&gw,nullptr,initIf,tcpip_input)) {
            netif_index_to_name(netif_get_index(&t.iface),t.name);
            t.added.store(t.name[0]?1:2);
        } else t.added.store(2);
    }
    // Only tcpip_thread changes the address. Removing the address invokes
    // tcp_netif_ip_addr_changed(), aborting stale TCP PCBs bound to it.
    // Never remove/re-add a netif while callbacks can still reference it.
    static void changeLink(void*) {
        auto& t=*self;
        const unsigned requested=t.active.load();
        const unsigned previous=t.bound.load();
        if(previous!=requested && !t.bindings.load()) {
            ip4_addr_t addr;
            if(previous) {
                t.bound.store(0);
                netif_set_link_down(&t.iface);
                netif_set_down(&t.iface);
                ip4_addr_set_zero(&addr);
                netif_set_ipaddr(&t.iface,&addr);
            } else if(requested) {
                memcpy(&addr.addr,t.ram->local,4);
                netif_set_ipaddr(&t.iface,&addr);
                netif_set_up(&t.iface);
                netif_set_link_up(&t.iface);
                t.bound.store(requested);
            }
        }
        t.pending.store(0);
    }
    void serviceLink() {
        if(added.load()!=1 || pending.load() || bound.load()==active.load()) return;
        pending.store(1);
        if(tcpip_try_callback(changeLink,nullptr)!=ERR_OK) pending.store(0);
    }
    static void release(pbuf *p) {
        auto *r=reinterpret_cast<Rx*>(p);
        auto &t=*self;
        if(r->datagram) --t.udpBusy;
        --t.rxBusy;
        t.busy[r-t.ram->rx].store(0);
    }
    // The custom pbuf owns its PSRAM slot until lwIP drops the final reference.
    bool inject(Protocol& proto,const uint8_t *data,unsigned n) {
        unsigned i=0;
        while(i<Buffers::rxSlots && busy[i].load()) ++i;
        if(i==Buffers::rxSlots) {++rxFull;++drops;return false;}
        Rx &r=ram->rx[i];
        bool replay=false;
        if(!proto.open(r.bytes,data,n,&replay)) {
            if(replay) ++replayed; else ++invalid;
            return false;
        }
        if(n==overhead) return true;
        if(!inner(r.bytes,n-overhead,ram->local,true) || !ram->allowed(r.bytes+12)) {
            ++drops;
            return false;
        }
        const bool udp=r.bytes[9]==17;
        if(udp && udpBusy.load()>=2) {++udpPressure;return false;}
        const unsigned len=(r.bytes[2]<<8)|r.bytes[3];
        r.buf.custom_free_function=release;
        auto *p=pbuf_alloced_custom(PBUF_RAW,len,PBUF_REF,&r.buf,r.bytes,mtu);
        if(!p) {++inputFail;++drops;return false;}
        r.datagram=udp;
        if(udp) ++udpBusy;
        peak(rxPeak,++rxBusy);
        busy[i].store(1);
        if(tcpip_input(p,&iface)!=ERR_OK) {pbuf_free(p);++inputFail;++drops;return false;}
        return true;
    }
};
}
