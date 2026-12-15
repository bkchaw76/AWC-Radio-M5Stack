#pragma once
#include "../MetadataUdpPacket.h"
#include "../UdpArtwork.h"

namespace wg03 {
// One subscription for both consumers. Retain only the most recent offer.
// The server keys a lease by the client's endpoint and accepts newer tokens.
struct Feed {
    unsigned generation=0,station=0;
    uint32_t token=0,sequence=0,lastRx=0,nextSend=0;
    bool active=false,ready=false,art=false;
    char title[512]{},artist[512]{};
    uint8_t id[artworkUdp::idSize]{};
    unsigned missed=0;

    void clear() {
        active=ready=false;
        title[0]=artist[0]=0;
        memset(id,0,sizeof(id));
    }
    bool select(unsigned gen,unsigned index,bool artwork,uint32_t now) {
        if(active && generation==gen && station==index && art==artwork &&
           (!ready || now-lastRx<12000)) return false;
        clear();
        generation=gen;station=index;art=artwork;active=true;
        ++token;nextSend=now;
        return true;
    }
    size_t subscribe(uint8_t* buf,const char* name,uint32_t now) {
        const size_t n=strlen(name);
        if(!active || !n || n>127 || int32_t(now-nextSend)<0) return 0;
        memcpy(buf,art?"AWQ2":"AWQ1",4);
        metadataUdp::write32(buf+4,token);
        memcpy(buf+8,name,n);
        nextSend=now+(ready?10000:2000);
        return 8+n;
    }
    bool accept(const uint8_t* data,size_t len,uint32_t now) {
        if(!active) return false;
        metadataUdp::Packet packet{};
        const uint8_t* offerId=nullptr;
        if(art) {
            artworkUdp::Offer offer{};
            if(!artworkUdp::decodeOffer(data,len,token,offer)) return false;
            packet={token,offer.sequence,offer.title,offer.titleSize,offer.artist,offer.artistSize};
            offerId=offer.id;
        } else if(!metadataUdp::decode(data,len,packet) || packet.token!=token) return false;
        if(ready && !metadataUdp::newer(packet.sequence,sequence)) return false;
        if(ready) missed+=packet.sequence-sequence-1;
        else nextSend=now+10000;
        sequence=packet.sequence;lastRx=now;ready=true;
        memcpy(title,packet.title,packet.titleSize);title[packet.titleSize]=0;
        memcpy(artist,packet.artist,packet.artistSize);artist[packet.artistSize]=0;
        if(offerId && *title && *artist) memcpy(id,offerId,sizeof(id));
        else memset(id,0,sizeof(id));
        return true;
    }
    const uint8_t* match(const char* song,const char* who,bool positioned) const {
        return ready && art && artworkUdp::validId(id) &&
            artworkUdp::sameText(reinterpret_cast<const uint8_t*>(title),strlen(title),song,positioned) &&
            artworkUdp::sameText(reinterpret_cast<const uint8_t*>(artist),strlen(artist),who,positioned)
            ? id : nullptr;
    }
};
inline bool canRequest(unsigned aac,unsigned pcm,bool remoteGta,bool quiet) {
    return quiet && aac>=(remoteGta?65536u:24576u) && pcm>=3072;
}
}
