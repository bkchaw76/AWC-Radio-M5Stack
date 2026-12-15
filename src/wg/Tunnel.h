#pragma once
#include <atomic>
#include <lwip/netif.h>
#include <lwip/tcpip.h>
#include <lwip/tcp.h>
#include "Protocol.h"


namespace proof {
// Permanent /32 interface. Socket bindings select it only for the radio service.
// Cross-core flags stay in internal SRAM. No crypto or UART on tcpip_thread.
struct Tx {
    alignas(4) uint8_t bytes[maxPacket];
    unsigned length, generation;
};
struct Rx {
    pbuf_custom buf;
    alignas(4) uint8_t bytes[mtu];
};
struct Buffers {
    Tx tx[3];
    Rx rx[5];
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
    std::atomic<unsigned> busy[5]{};
    static Tunnel *self;

    static err_t output(netif*,pbuf *p,const ip4_addr_t *dst) {
        Tunnel &t=*self;
        const unsigned generation=t.active.load();
        if(!generation || !t.ram->allowed(reinterpret_cast<const uint8_t*>(&dst->addr)) || p->tot_len>mtu) {
            ++t.drops;return ERR_RTE;
        }
        const unsigned w=t.put.load();
        if(w-t.take.load()>=3) {++t.drops; return ERR_MEM;}
        Tx &slot=t.ram->tx[w%3];
        slot.generation=generation;
        slot.length=pbuf_copy_partial(p,slot.bytes+16,p->tot_len,0);
        if(slot.length!=p->tot_len || !inner(slot.bytes+16,slot.length,t.ram->local,false)) {
            ++t.drops;return ERR_RTE;
        }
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
        memcpy(&addr.addr,t.ram->local,4);
        IP4_ADDR(&mask,255,255,255,255);
        ip4_addr_set_zero(&gw);
        if(netif_add(&t.iface,&addr,&mask,&gw,nullptr,initIf,tcpip_input)) {
            netif_set_up(&t.iface);
            netif_set_link_up(&t.iface);
            netif_index_to_name(netif_get_index(&t.iface),t.name);
            t.added.store(t.name[0]?1:2);
        } else t.added.store(2);
    }
    static void release(pbuf *p) {
        auto *r=reinterpret_cast<Rx*>(p);
        auto &t=*self;
        t.busy[r-t.ram->rx].store(0);
    }
    // The custom pbuf owns its PSRAM slot until lwIP drops the final reference.
    bool inject(Protocol& proto,const uint8_t *data,unsigned n) {
        unsigned i=0;
        while(i<5 && busy[i].load()) ++i;
        if(i==5) {++drops;return false;}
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
        const unsigned len=(r.bytes[2]<<8)|r.bytes[3];
        r.buf.custom_free_function=release;
        auto *p=pbuf_alloced_custom(PBUF_RAW,len,PBUF_REF,&r.buf,r.bytes,mtu);
        if(!p) {++drops;return false;}
        busy[i].store(1);
        if(tcpip_input(p,&iface)!=ERR_OK) {pbuf_free(p);++drops;return false;}
        return true;
    }
};
}
