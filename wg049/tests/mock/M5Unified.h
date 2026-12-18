#pragma once
#include <cassert>
#include <cstdlib>
#include <cstring>
#include <stdint.h>
#include <algorithm>
static unsigned clockMs=0,drawCalls=0,labels=0,lcdRows=0;
static uint16_t lcd[240][320];
using portMUX_TYPE=int;
#define portMUX_INITIALIZER_UNLOCKED 0
#define portENTER_CRITICAL(x) do {assert(++*(x)==1);} while(0)
#define portEXIT_CRITICAL(x) do {assert(--*(x)==0);} while(0)
static unsigned millis(){return clockMs;}
static unsigned micros(){return clockMs*1000;}
static void vTaskDelay(int n){clockMs+=unsigned(n);}
namespace fonts {constexpr int Font0=0;}
constexpr int middle_center=0;
struct FakeDisplay {
  int lines=0;
  void setClipRect(int,int,int,int h){lines=h;}
  void clearClipRect(){lines=0;}
  void waitDMA(){}
};
static struct FakeBoard { FakeDisplay Display; } M5;
struct M5Canvas {
  explicit M5Canvas(FakeDisplay*){}
  uint16_t* ptr=nullptr;
  void* getBuffer(){return ptr;}
  void setBuffer(void* pixels,int,int,int){ptr=static_cast<uint16_t*>(pixels);}
  void setFont(const int*){}
  void setTextSize(int){}
  void setTextDatum(int){}
  void setClipRect(int,int,int,int){}
  void setTextColor(uint16_t,uint16_t){}
  void clearClipRect(){}
  void drawString(const char*,int,int){++labels;}
  void pushSprite(int x,int y){
    const int h=M5.Display.lines;
    assert(!x && y>=0 && h>0 && h<=32 && y+h<=240);
    memcpy(&lcd[y][0],ptr,size_t(320*h)*2);
    ++drawCalls;lcdRows+=h;
  }
};
