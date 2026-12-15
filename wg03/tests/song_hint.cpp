#include "wg/SongHint.h"
#include "wg/Feed.h"
#include "ArtworkCache.h"
#include <cassert>
#include <string>

using namespace wg03;
using Cache=albumArtwork::ArtworkCache;
using Result=Cache::Result;

static bool offer(Feed& f,uint32_t token,uint32_t seq,const char* title,const char* who,uint8_t id) {
    uint8_t bytes[260]={};
    memcpy(bytes,"AWM2",4);
    metadataUdp::write32(bytes+4,token);
    metadataUdp::write32(bytes+8,seq);
    bytes[13]=uint8_t(strlen(title));
    bytes[15]=uint8_t(strlen(who));
    bytes[16]=id;
    memcpy(bytes+36,title,bytes[13]);
    memcpy(bytes+36+bytes[13],who,bytes[15]);
    return f.accept(bytes,36+bytes[13]+bytes[15],1000);
}

static void cacheRoundTrip(const Feed& f,const uint8_t* id) {
    static artworkUdp::Assembly image{};
    image.begin(id);
    Cache cache;
    assert(cache.lookup(image)==Result::Miss);
    uint8_t reply[39]={};
    memcpy(reply,"AWA1",4);
    metadataUdp::write32(reply+4,f.token);
    memcpy(reply+8,id,16);
    metadataUdp::write32(reply+24,99);
    reply[29]=4;
    reply[35]=255;reply[36]=216;reply[37]=255;reply[38]=217;
    metadataUdp::write32(reply+30,artworkUdp::crc32(0,reply+35,4));
    assert(!image.accept(reply,sizeof(reply),f.token-1,99));
    assert(image.accept(reply,sizeof(reply),f.token,99) && image.verified());
    size_t saved=0;
    cache.start();
    Result r=Result::More;
    for(unsigned i=0;i<30 && r==Result::More;++i) r=cache.save(image,saved);
    assert(r==Result::Saved && opens==closes);
    image.begin(id);
    assert(cache.lookup(image)==Result::More);
    assert(cache.readBlock(image)==Result::Hit && image.verified());
    assert(opens==closes);
}

static void playback(const char* station,uint8_t key) {
    Feed f;
    SongHint h;
    const char* title="一支獨秀";
    const char* who="羅志祥";
    uint8_t b[135]={};
    assert(!h.select(false,title,who)); // disabled or unpositioned
    assert(!h.select(true,station,""));
    assert(h.select(true,title,who));
    const uint32_t now=0xffffffc0;
    assert(f.select(1,4,true,now));
    assert(f.subscribe(b,station,now)==8+strlen(station) && !memcmp(b,"AWQ2",4));
    h.subscribed(now);
    assert(!h.select(true,title,who));
    assert(!h.field(b,f.token,now+99,false));
    assert(h.field(b,f.token,now+100,false)==9+strlen(title));
    assert(!memcmp(b,"AWS1",4) && metadataUdp::read32(b+4)==f.token && b[8]==0);
    assert(!memcmp(b+9,title,strlen(title)));
    assert(h.field(b,f.token,now+200,false)==9+strlen(who));
    assert(b[8]==1 && !memcmp(b+9,who,strlen(who)));
    assert(offer(f,f.token,1,station,"",0) && !f.match(title,who,true));
    assert(offer(f,f.token,2,"Later",who,1) && !f.match(title,who,true));
    assert(!h.field(b,f.token,now+1399,false));
    assert(h.field(b,f.token,now+1400,false) && b[8]==0);
    assert(h.field(b,f.token,now+1500,false) && b[8]==1);
    assert(!h.field(b,f.token,now+3000,false));
    assert(offer(f,f.token,3,title,who,0) && !f.match(title,who,true));
    assert(offer(f,f.token,4,title,who,key));
    const auto* id=f.match(title,who,true);
    assert(id && *id==key);
    cacheRoundTrip(f,id);
    const auto old=f.token;
    assert(h.select(true,title,"New artist"));
    f.clear();
    assert(f.select(1,4,true,3001) && !f.match(title,who,true));
    assert(!offer(f,old,5,title,who,key));
    assert(h.select(true,"","") && !h.selected()); // fallback, ad or talk
    h.subscribed(3100);
    assert(!h.field(b,f.token,4000,false));
    for(unsigned i=2;i<102;++i) {
        assert(f.select(i,i%2,true,4100+i));
        assert(!offer(f,f.token-1,6,title,who,key));
    }
}

int main() {
    static_assert(sizeof(SongHint)<=236,"bounded PSRAM state");
    playback("LOVE 972",1);
    playback("CAPITAL 958",2);
    uint8_t bytes[135]={};
    const std::string limit(112,'x');
    SongHint h;
    assert(!h.select(true,(limit+"x").c_str(),"artist"));
    assert(h.select(true,limit.c_str(),limit.c_str()));
    h.subscribed(0);
    assert(h.field(bytes,7,100,false)==121 && h.field(bytes,7,200,false)==121);
    assert(!h.field(bytes,7,1400,true) && !h.pending);
    assert(h.select(false,"song","artist") && !h.selected());
    assert(!canRequest(24575,4000,false,true) && !canRequest(32768,3071,false,true));
    assert(!canRequest(102400,4000,false,false));
    puts("PASS Singapore audible cues, pacing, ID isolation, stale chunks, SD miss/save/hit and pressure");
}
