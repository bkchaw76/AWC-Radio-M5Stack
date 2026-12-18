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
static unsigned uxTaskGetStackHighWaterMark(void*){return 2048;}
namespace radioHealth { inline uint32_t displayTicks(){return clockMs;} }
namespace fonts {constexpr int Font0=0;}
constexpr int middle_center=0;
struct FakeDisplay {
  int lines=0,left=0,width=0;
  bool open=false,fenced=false;
  void startWrite(){assert(!open);open=true;fenced=false;}
  void endWrite(){assert(open && fenced);open=false;}
  void setClipRect(int x,int,int w,int h){lines=h;left=x;width=w;}
  void clearClipRect(){assert(!open);lines=0;}
  void waitDMA(){assert(open);fenced=true;}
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
    const int l=M5.Display.left,w=M5.Display.width;
    assert(M5.Display.open && !x && y>=0 && h>0 && h<=120 && y+h<=240);
    assert(l>=0 && w>0 && l+w<=320);
    for(int j=0;j<h;++j)memcpy(&lcd[y+j][l],ptr+320*j+l,size_t(w)*2);
    ++drawCalls;lcdRows+=h;
  }
};
