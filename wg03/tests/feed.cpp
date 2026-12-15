#include "wg/Feed.h"
#include "wg/Policy.h"
#include "SetupModel.h"
#include "SingaporeMetadata.h"
#include <cassert>
#include <cstdio>
#include <string>
#include <vector>
using namespace wg03;

static void text(Feed& f,uint32_t token,uint32_t seq,uint8_t art,const char* title,
                 const char* artist,uint32_t now,bool expected=true) {
    uint8_t wire[1058]={};
    memcpy(wire,f.art?"AWM2":"AWM1",4);
    metadataUdp::write32(wire+4,token);
    metadataUdp::write32(wire+8,seq);
    size_t n=f.art?36:16;
    if(f.art) wire[16]=art;
    wire[13]=uint8_t(strlen(title));wire[15]=uint8_t(strlen(artist));
    memcpy(wire+n,title,wire[13]);n+=wire[13];
    memcpy(wire+n,artist,wire[15]);n+=wire[15];
    assert(f.accept(wire,n,now)==expected);
}
static void icy() {
    SingaporeMetadata m;
    m.open(3,77,true);
    std::vector<uint8_t> bytes;
    std::string audio;
    auto block=[&](std::string marker) {
        bytes.push_back('A');bytes.push_back('B');bytes.push_back('C');
        unsigned n=(marker.size()+15)/16;
        bytes.push_back(uint8_t(n));
        marker.resize(n*16);
        bytes.insert(bytes.end(),marker.begin(),marker.end());
    };
    block("StreamTitle='Artist - Track';");
    block("");
    block("StreamTitle='';");
    block("StreamTitle='Singer - Love';"+std::string(4052,' '));
    for(auto byte:bytes) if(m.strip(&byte,1,audio.size())) audio+=char(byte);
    assert(audio=="ABCABCABCABC");
    SingaporeText t;
    auto play=[&](unsigned pos,const char* title) {
        m.frame(pos,12,false);
        m.wrotePcm(pos*100);
        m.advance(pos*100+1);
        assert(m.snapshot(12,t) && !strcmp(t.title,title));
    };
    play(0,"");play(3,"Track");play(6,"Track");play(9,"");play(12,"Love");
    assert(!strcmp(t.artist,"Singer"));
    t={};
    assert(m.snapshot(13,t) && !t.title[0]);
}
int main(){
    using namespace wg02;
    assert(needsTunnel(Public,false) && !needsTunnel(Public,true));
    assert(needsTunnel(Remote,false) && !needsTunnel(Lan,true) && !needsTunnel(Idle,false));
    assert(ready(Public,false,false) && !ready(Remote,false,false));
    assert(canRequest(65536,3072,true,true) && !canRequest(65535,3072,true,true));
    assert(!canRequest(100000,4096,true,false) && !canRequest(65536,2047,true,true));
    assert(canRequest(32768,4000,false,true));
    using setupUi::Item;
    assert(setupUi::step(Item::Speaker,false,false)==Item::Artwork);
    assert(setupUi::step(Item::Artwork,false,false)==Item::WireGuard);
    assert(setupUi::step(Item::WireGuard,false,false)==Item::Theme);
    Feed f;
    static_assert(sizeof(Feed)<1152,"one offer");
    uint8_t q[135];
    f.token=0xfffffffe;
    for(unsigned gen=0;gen<200;++gen) {
        const auto old=f.token;
        assert(f.select(gen,gen%3,true,0));
        assert(!f.match("Song","Singer",false));
        assert(f.subscribe(q,"GTA",0)==11 && !memcmp(q,"AWQ2",4));
        assert(!f.subscribe(q,"GTA",1000));
        text(f,old,1,3,"Song","Singer",1,false);
        text(f,f.token,0xffffffff,3,"Song","Singer",2);
        assert(*f.match("Song","Singer",true)==3 && !f.match("Other","Singer",true));
        assert(!f.select(gen,gen%3,true,3));
        text(f,f.token,0,4,"Song","Singer",4);
        assert(*f.match("Song","Singer",false)==4);
        text(f,f.token,0,3,"Song","Singer",5,false);
        text(f,f.token,1,0,"Song","Singer",6);
        assert(!f.match("Song","Singer",false));
        text(f,f.token,2,0,"DJ","",7);
        assert(!strcmp(f.title,"DJ") && !f.artist[0]);
        text(f,f.token,3,0,"","",8);
        assert(!f.title[0] && !f.artist[0]);
        assert(!f.select(gen,gen%3,true,12007));
        assert(f.select(gen,gen%3,true,12008) && !f.ready);
        f.clear();assert(!f.active && !f.ready);
        assert(f.select(gen,gen%3,false,15000));
        assert(f.subscribe(q,"GTA",15000)==11 && !memcmp(q,"AWQ1",4));
        text(f,f.token,1,0,"Talk","",15001);
        assert(!strcmp(f.title,"Talk"));
    }
    icy();
    puts("PASS WG.03 shared subscriptions, stale tokens, talk, withdrawal, GUI, pressure and positioned native ICY");
}
