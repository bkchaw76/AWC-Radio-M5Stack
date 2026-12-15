#pragma once
#include <atomic>
#include <lwip/netif.h>
#include <lwip/tcpip.h>
#include <lwip/tcp.h>
#include "Protocol.h"
#include "Reply.h"

namespace proof {
// One short-lived HTTP PCB. Raw API and netif changes only on tcpip_thread.
// Cross-core flags stay in internal SRAM. No crypto or UART on tcpip_thread.
struct Tx {
    alignas(4) uint8_t bytes[maxPacket];
    unsigned length;
};
struct Rx {
    pbuf_custom buf;
    alignas(4) uint8_t bytes[mtu];
};
struct Buffers {
    Tx tx[3];
    Rx rx[5];
    Reply reply;
    uint8_t local[4],prefix;
    bool allowed(const uint8_t *ip) const {
        return home(ip) && ((ip[3]^8)>>(32-prefix))==0;
    }
};
struct Tunnel {
    netif iface;
    tcp_pcb *pcb;
    bool added;
    Buffers *ram;
    enum State : unsigned {Idle, Running, Complete, Bad, Removed};
    std::atomic<unsigned> state{Idle}, put{0}, take{0}, drops{0};
    std::atomic<unsigned> busy[5]{};
    static Tunnel *self;

    static err_t output(netif*,pbuf *p,const ip4_addr_t *dst) {
        Tunnel &t=*self;
        if(!t.ram->allowed(reinterpret_cast<const uint8_t*>(&dst->addr)) || p->tot_len>mtu) return ERR_RTE;
        const unsigned w=t.put.load();
        if(w-t.take.load()>=3) {++t.drops; return ERR_MEM;}
        Tx &slot=t.ram->tx[w%3];
        slot.length=pbuf_copy_partial(p,slot.bytes+16,p->tot_len,0);
        if(slot.length!=p->tot_len || !inner(slot.bytes+16,slot.length,t.ram->local,false)) return ERR_RTE;
        t.put.store(w+1);
        return ERR_OK;
    }
    static err_t initIf(netif *n) {
        n->name[0]='w';n->name[1]='g';
        n->mtu=mtu;n->flags=0;n->output=output;
        return ERR_OK;
    }
    static void error(void*,err_t) {
        self->pcb=nullptr;
        self->state.store(Bad);
    }
    static err_t connected(void*,tcp_pcb *p,err_t e) {
        static const char request[]="GET /api/stations HTTP/1.0\r\nHost: 192.168.8.8:8088\r\nConnection: close\r\n\r\n";
        if(e!=ERR_OK || tcp_write(p,request,sizeof(request)-1,TCP_WRITE_FLAG_COPY)!=ERR_OK ||
           tcp_output(p)!=ERR_OK) self->state.store(Bad);
        return ERR_OK;
    }
    static err_t receive(void*,tcp_pcb *p,pbuf *b,err_t e) {
        Reply &r=self->ram->reply;
        if(!b) {
            bool good=e==ERR_OK && r.ok() && self->state.load()==Running;
            tcp_err(p,nullptr);tcp_recv(p,nullptr);
            self->pcb=nullptr;
            // One-shot probe. Peer sent FIN. Retire the PCB before removing
            // wg0 so no FIN retransmission can outlive its interface binding.
            tcp_abort(p);
            self->state.store(good?Complete:Bad);
            return ERR_ABRT;
        }
        bool good=e==ERR_OK;
        for(auto *q=b;good && q;q=q->next)
            good=r.feed(static_cast<const uint8_t*>(q->payload),q->len);
        tcp_recved(p,b->tot_len);
        pbuf_free(b);
        if(!good) self->state.store(Bad);
        return ERR_OK;
    }
    static void launch(void*) {
        auto &t=*self;
        ip4_addr_t addr,mask,gw;
        memcpy(&addr.addr,t.ram->local,4);
        IP4_ADDR(&mask,255,255,255,255);
        ip4_addr_set_zero(&gw);
        t.added=netif_add(&t.iface,&addr,&mask,&gw,nullptr,initIf,tcpip_input)!=nullptr;
        if(t.added) {
            netif_set_up(&t.iface);
            netif_set_link_up(&t.iface);
            t.pcb=tcp_new_ip_type(IPADDR_TYPE_V4);
            if(t.pcb) {
                ip_addr_t src,dst;
                ip_addr_copy_from_ip4(src,addr);
                IP_ADDR4(&dst,192,168,8,8);
                // Explicit split tunnel, no global route change or direct retry.
                tcp_bind_netif(t.pcb,&t.iface);
                tcp_err(t.pcb,error);
                tcp_recv(t.pcb,receive);
                if(tcp_bind(t.pcb,&src,0)==ERR_OK &&
                   tcp_connect(t.pcb,&dst,8088,connected)==ERR_OK) return;
            }
        }
        t.state.store(Bad);
    }
    static void teardown(void*) {
        auto &t=*self;
        if(t.pcb) {
            tcp_err(t.pcb,nullptr);tcp_recv(t.pcb,nullptr);
            tcp_abort(t.pcb);t.pcb=nullptr;
        }
        if(t.added) {
            netif_set_link_down(&t.iface);
            netif_set_down(&t.iface);
            netif_remove(&t.iface);
            t.added=false;
        }
        t.state.store(Removed);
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
        if(!proto.open(r.bytes,data,n)) return false;
        if(n==overhead) return true;
        if(!inner(r.bytes,n-overhead,ram->local,true) || !ram->allowed(r.bytes+12)) return false;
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
