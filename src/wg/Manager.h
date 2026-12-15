#pragma once
#include "Policy.h"
namespace wg02 {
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
    unsigned tx,rx,drops,stack,handshakes;
    const char* route;
};
Stats stats();
}
