#pragma once
#include "../MetadataUdpPacket.h"

namespace wg03 {
// Display-owned PSRAM, one bounded pair. AWQ2 still selects the station.
// Two paced fields let the server identify the audible ICY cue for this
// subscription without a second audio stream or a larger tunnel datagram.
struct SongHint {
    static constexpr size_t limit=112;
    char title[limit+1]{},artist[limit+1]{};
    uint32_t due=0;
    unsigned pending=0;
    bool selected() const {return title[0] && artist[0];}

    bool select(bool enabled,const char* song,const char* who) {
        if(!enabled || !*song || !*who || strlen(song)>limit || strlen(who)>limit) {
            song=who="";
        }
        if(!strcmp(title,song) && !strcmp(artist,who)) return false;
        memcpy(title,song,strlen(song)+1);
        memcpy(artist,who,strlen(who)+1);
        pending=0;
        return true; // Caller must rotate the subscription token.
    }

    void subscribed(uint32_t now) {
        pending=selected()?4u:0u;
        due=now+100;
    }

    size_t field(uint8_t* out,uint32_t token,uint32_t now,bool matched) {
        if(!pending || int32_t(now-due)<0) return 0;
        if(pending<=2 && matched) {pending=0;return 0;}
        const bool second=(pending&1u)!=0;
        const char* value=second?artist:title;
        const size_t length=strlen(value);
        memcpy(out,"AWS1",4);
        metadataUdp::write32(out+4,token);
        out[8]=second?1:0;
        memcpy(out+9,value,length);
        --pending;
        due=now+(second?1200:100);
        return 9+length;
    }
};
} // namespace wg03
