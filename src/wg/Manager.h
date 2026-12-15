#pragma once
#include "Policy.h"
namespace wg02 {
void stage(const char* name,const char* result,uint32_t milliseconds,unsigned code=0);
void joining(bool active);
void begin();
bool fallback(char* ssid,char* key);
void releaseRoute();
unsigned connectedGeneration();
bool streamCurrent(unsigned id);
bool verifyRemote(int s,unsigned id);
int dialRemote(int socketFd,unsigned id);
unsigned metadataPath(); // zero unavailable, one LAN, otherwise authenticated epoch
int openMetadata(unsigned path,unsigned& port);
bool roomForArtwork();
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
    unsigned rejected,rejectedFin,stale,txFull,rxFull,inputFail,sendFail,refused,rxBusy,rxPeak,txPeak,pumpGap,opened,closed,udpPressure;
    const char* route;
};
Stats stats();
}
