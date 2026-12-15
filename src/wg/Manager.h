#pragma once
#include "Policy.h"
namespace wg02 {
void stage(const char* name,const char* result,uint32_t milliseconds,unsigned code=0);
void joining(bool active);
void begin();
bool fallback(char* ssid,char* key);
void releaseRoute();
void network();
void useTunnel();
bool selectStream(bool internet);
bool canTry();
bool isLan();
bool enabled();
void toggle();
bool saveFailed();
Status status();
struct Stats {
    unsigned tx,rx,drops,stack,handshakes,invalid,replayed,logDrops;
    const char* route;
};
Stats stats();
}
