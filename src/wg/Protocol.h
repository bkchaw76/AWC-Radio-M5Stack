#pragma once
#include <stdint.h>
#include <string.h>
extern "C" {
#include "workspace.h"
}

namespace proof {
constexpr unsigned mtu=1280, overhead=32, maxPacket=mtu+overhead;
static_assert(sizeof(message_transport_data)==16 && sizeof(message_handshake_initiation)==148 &&
              sizeof(message_handshake_response)==92, "WireGuard layout");

inline bool home(const uint8_t *ip) {
    return ip[0]==192 && ip[1]==168 && ip[2]==8 && ip[3] && ip[3]!=255;
}
inline bool inner(const uint8_t *data, size_t n, const uint8_t *local, bool inbound) {
    if(n<20 || n>mtu || data[0]!=0x45 || (data[6]&0x3f) || data[7]) return false;
    size_t len=(data[2]<<8)|data[3];
    const auto* server=data+(inbound?12:16);
    if(len<28 || len>n || n-len>=16 || !home(server) ||
       memcmp(data+(inbound?16:12),local,4)) return false;
    if(data[9]==6) return len>=40; // unchanged TCP path
    // Only the existing metadata service can use inner UDP. Check the
    // authenticated inner lengths, direction, service address and port.
    if(data[9]!=17 || server[3]!=8 || unsigned((data[24]<<8)|data[25])!=len-20) return false;
    const unsigned off=inbound?20:22;
    return ((data[off]<<8)|data[off+1])==8089 &&
           (inbound?(len>=44 && len<=28+1059):(len>=36 && len<=28+135));
}

struct Protocol {
    wireguard_device device;
    wireguard_peer& peer() {return device.peers[0];}
    bool init(const uint8_t *priv,const uint8_t *pub,const uint8_t *psk) {
        crypto_zero(&device,sizeof(device));
        wireguard_init();
        return wireguard_device_init(&device,priv) &&
               !crypto_equal(device.public_key,pub,32) &&
               wireguard_peer_init(&device,&peer(),pub,psk);
    }
    bool begin(message_handshake_initiation& msg) {
        if(!wireguard_create_handshake_initiation(&device,&peer(),&msg)) return false;
        memcpy(peer().handshake_mac1,msg.mac1,16);
        peer().handshake_mac1_valid=true;
        return true;
    }
    bool accept(uint8_t *data,size_t n) {
        auto& p=peer();
        if(!p.handshake.valid || !p.handshake.initiator) return false;
        switch(wireguard_get_message_type(data,n)) {
        case MESSAGE_COOKIE_REPLY: {
            auto *r=reinterpret_cast<message_cookie_reply*>(data);
            if(r->receiver==p.handshake.local_index) wireguard_process_cookie_message(&device,&p,r);
            return false;
        }
        case MESSAGE_HANDSHAKE_RESPONSE: {
            auto *r=reinterpret_cast<message_handshake_response*>(data);
            if(r->receiver!=p.handshake.local_index ||
               !wireguard_check_mac1(&device,data,n-32,r->mac1) ||
               !wireguard_process_handshake_response(&device,&p,r)) return false;
            wireguard_start_session(&p,true);
            p.handshake_mac1_valid=false;
            return p.curr_keypair.valid;
        }
        default:return false;
        }
    }
    // Caller supplied the plaintext at offset 16. The core increments the nonce.
    unsigned seal(uint8_t *packet,unsigned n) {
        auto& k=peer().curr_keypair;
        if(n>mtu || !k.valid || !k.sending_valid || k.sending_counter>=REJECT_AFTER_MESSAGES ||
           wireguard_expired(k.keypair_millis,REJECT_AFTER_TIME)) return 0;
        unsigned padded=(n+15)&~15u;
        memset(packet,0,16);
        packet[0]=MESSAGE_TRANSPORT_DATA;
        memcpy(packet+4,&k.remote_index,4);
        U64TO8_LITTLE(packet+8,k.sending_counter);
        memset(packet+16+n,0,padded-n);
        wireguard_encrypt_packet(packet+16,packet+16,padded,&k);
        return padded+overhead;
    }
    bool open(uint8_t *out,const uint8_t *packet,unsigned n,bool* replay=nullptr) {
        if(replay) *replay=false;
        if(n<overhead || n>maxPacket || wireguard_get_message_type(packet,n)!=MESSAGE_TRANSPORT_DATA) return false;
        auto& k=memcmp(packet+4,&peer().curr_keypair.local_index,4)
            ? peer().prev_keypair : peer().curr_keypair;
        if(!k.valid || !k.receiving_valid || memcmp(packet+4,&k.local_index,4) ||
           wireguard_expired(k.keypair_millis,REJECT_AFTER_TIME)) return false;
        uint64_t seq=U8TO64_LITTLE(packet+8);
        if(seq>=REJECT_AFTER_MESSAGES || !wireguard_decrypt_packet(out,packet+16,n-16,seq,&k))
            return false;
        if(wireguard_check_replay(&k,seq)) return true;
        if(replay) *replay=true;
        return false;
    }
};
}
