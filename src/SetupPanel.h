#pragma once
#include "SetupModel.h"
#include "wg/Manager.h"
#include "DisplayTheme.h"
#include "NowPlaying.h"
#include "VolumeOverlay.h"
#include <esp_wifi.h>
#include <WiFi.h>
#include <cstdio>

namespace setupUi {
struct RadioLink {
  Peer peer;
  bool enabled, connected;
  const char* output;
};
RadioLink cachedLink();

// Display worker only. The overlay is hidden in Setup. Repaint its 144x22
// canvas completely in RAM before replacing a single changed value on LCD.
class Panel {
  Cadence refresh;
  char old[9][24] = {};
  char oldName[64] = {};
  int priorLevel = -1, priorSignal = -1;
  Item menuCursor = Item::Count;
  bool inMenu = false;
  bool initial = false;
  M5Canvas* row = nullptr;

  static int y(Item page, unsigned i) {
    return page == Item::Link ? 35 + 22*i : page == Item::Network ? 46 + 30*i : 59 + 42*i;
  }

  void text(const char* str, int x, int cy, bool heading = false) {
    auto& d = M5.Display;
    d.setTextDatum(middle_left);
    d.setTextSize(1);
    d.setTextColor(heading ? displayTheme::colors().accent : displayTheme::colors().fg,displayTheme::colors().bg);
    d.drawString(str,x,cy,&setupFont(heading));
  }

  void value(unsigned i, const char* label, const char* str, int level = -1) {
    if (!str || !*str) str = "N/A";
    const Item page = refresh.page;
    const int cy = y(page,i);
    const bool name = (page == Item::Link && i == 2) || (page == Item::Network && i == 1);
    char* last = name ? oldName : old[i];
    const bool battery = page == Item::Power && i == 0;
    const bool signal = page == Item::Network && i == 3;
    int& indicator = battery ? priorLevel : priorSignal;
    if (!initial && !strcmp(last,str) && (!(battery || signal) || indicator == level)) return;
    if (initial) text(label,12,cy);
    if (battery || signal) indicator = level;
    strlcpy(last,str,name ? sizeof(oldName) : sizeof(old[i]));
    if (!row) {
      M5.Display.fillRect(164,cy-11,144,22,displayTheme::colors().bg);
      text("N/A",164,cy);
      return;
    }
    auto& c = *row;
    c.fillSprite(displayTheme::colors().bg);
    c.setTextSize(1);
    c.setTextDatum(middle_right);
    c.setTextColor(displayTheme::colors().fg,displayTheme::colors().bg);
    const auto* font = &setupFont(false);
    char shown[68];
    strlcpy(shown,last,sizeof(shown));
    for (char* p=shown; *p; ++p) if (uint8_t(*p)<32 || *p==127) *p='?';
    if ((name || (page==Item::Link && i==3)) && c.textWidth(shown,font)>142) c.setTextSize(0.88f);
    size_t n = strlen(shown);
    while (n && c.textWidth(shown,font)>142) {
      do { --n; } while (n && (uint8_t(shown[n])&0xc0)==0x80);
      memcpy(shown+n,"...",4);
    }
    c.drawString(shown,143,11,font);
    c.setTextSize(1);
    if (battery && level >= 0) {
      c.drawRoundRect(3,4,72,14,3,displayTheme::colors().fg);
      c.fillRect(75,8,3,6,displayTheme::colors().fg);
      if (level) c.fillRect(6,7,(level*66+99)/100,8,displayTheme::colors().accent);
    } else if (signal && level >= 0) {
      for (int b=0;b<4;++b) c.fillRect(22+8*b,15-4*b,6,4+4*b,b<level?displayTheme::colors().accent:displayTheme::colors().track);
    }
    c.pushSprite(164,cy-11);
    M5.Display.waitDMA();
  }

  void power() {
    auto& p = M5.Power;
    // Both Core2 PMICs expose VBUS presence at REG00 bit 5. Keep I/O
    // failure distinct from "unplugged". Do not infer USB from charging.
    uint8_t status = 0, present = 0;
    bool bus = false, battery = false;
    if (p.getType()==m5::Power_Class::pmic_axp192) {
      bus = p.Axp192.readRegister(0x00,&status,1);
      battery = p.Axp192.readRegister(0x01,&present,1) && (present & 0x20);
    } else if (p.getType()==m5::Power_Class::pmic_axp2101) {
      bus = p.Axp2101.readPmuStatus1(&status);
      battery = bus && (status & 8);
    }
    int mv = battery ? p.getBatteryVoltage() : -1;
    int level = -1;
    if (mv>0 && p.getType()==m5::Power_Class::pmic_axp192) {
      int8_t estimate;
      if (p.Axp192.getBatteryLevel(&estimate)) level=estimate;
    } else if (mv>0 && p.getType()==m5::Power_Class::pmic_axp2101) {
      // Same gauge register as getBatteryLevel(), preserving I/O errors.
      uint8_t gauge;
      if (p.Axp2101.readRegister(0xA4,&gauge,1)) level=gauge;
    }
    if (level<0 || level>100) level=-1;
    char buf[24];
    snprintf(buf,sizeof(buf),"%d%%",level);
    value(0,"Battery",level<0?"N/A":buf,level);
    const char* charge="N/A";
    using State = m5::charge_state_t;
    if (battery) switch(p.getChargeState()) {
      case State::charging: charge="Charging"; break;
      case State::not_charging: charge="Not charging"; break;
      case State::full: charge="Full"; break;
      case State::disabled: charge="Disabled"; break;
      case State::discharging: charge="Discharging"; break;
      case State::idle: charge="Idle"; break;
      default: break;
    }
    value(1,"Charge state",charge);
    snprintf(buf,sizeof(buf),"%d.%03d V",mv/1000,mv%1000);
    value(2,"Battery voltage",mv>0?buf:"N/A");
    value(3,"USB power",!bus?"N/A":(status&32)?"Present":"Absent");
  }

  void network() {
    wifi_ap_record_t ap{};
    const auto result = esp_wifi_sta_get_ap_info(&ap);
    const bool ok = result == ESP_OK;
    value(0,"Wi-Fi",ok?"Connected":result==ESP_ERR_WIFI_NOT_CONNECT?"Disconnected":"N/A");
    char ssid[33]={};
    if (ok) memcpy(ssid,ap.ssid,32);
    value(1,"SSID",ssid);
    char buf[24];
    const IPAddress ip = ok ? WiFi.localIP() : IPAddress(0,0,0,0);
    snprintf(buf,sizeof(buf),"%u.%u.%u.%u",unsigned(ip[0]),unsigned(ip[1]),unsigned(ip[2]),unsigned(ip[3]));
    value(2,"IP address",uint32_t(ip)?buf:"N/A");
    const bool valid = ok && ap.rssi<0 && ap.rssi!=-128;
    snprintf(buf,sizeof(buf),"%d dBm",int(ap.rssi));
    value(3,"Wi-Fi RSSI",valid?buf:"N/A",valid?int(bars(ap.rssi)):-1);
    snprintf(buf,sizeof(buf),"%u",unsigned(ap.primary));
    value(4,"Channel",ok && ap.primary?buf:"N/A");
    value(5,"Link speed","N/A");
  }

  void link() {
    const auto bt = cachedLink();
    const bool known = bt.connected && bt.peer.known();
    value(0,"Bluetooth",bt.enabled?"Enabled":"Disabled");
    value(1,"Connection",bt.connected?"Connected":"Disconnected");
    value(2,"Device",known?bt.peer.label():"N/A");
    const auto* a=bt.peer.remote;
    char address[18];
    snprintf(address,sizeof(address),"%02X:%02X:%02X:%02X:%02X:%02X",
             unsigned(a[0]),unsigned(a[1]),unsigned(a[2]),unsigned(a[3]),unsigned(a[4]),unsigned(a[5]));
    value(3,"Device MAC",known?address:"N/A");
    value(4,"Profile",bt.connected?"A2DP Source":"N/A");
    // IDF 4.4.7 AUDIO_CFG is sink-only. PCM input is not negotiation.
    value(5,"Codec","N/A");
    value(6,"Rate / channels","N/A");
    value(7,"Bluetooth RSSI","N/A");
    value(8,"Audio output",bt.output);
  }
 public:
  void leave() { refresh.page=Item::Count; inMenu=false; }
  uint32_t remaining(uint32_t now) const {
    const uint32_t elapsed = now-refresh.last;
    return !info(refresh.page)?1000:elapsed>=1000?1:1000-elapsed;
  }
  void show(Item page, VolumeOverlay& overlay) {
    initial = page!=refresh.page;
    if (!refresh.due(page,millis())) return;
    inMenu=false;
    if (initial) {
      M5.Display.fillScreen(displayTheme::colors().bg);
      text(title(page),12,12,true);
      text("A/C Pages     B Back     Hold B Exit",12,231);
    }
    auto* nextRow=overlay.setupRow();
    if (!row && nextRow) initial=true;
    row=nextRow;
    if (page==Item::Power) power();
    else if (page==Item::Network) network();
    else link();
  }
  template<class Surface> static void paint(Surface& surface,int left,int top,wg02::Status wgState) {
    const auto& palette=displayTheme::colors();
    const bool on=wgState!=wg02::Disabled;
    surface.fillRect(left,top,144,22,palette.bg);
    surface.setTextDatum(middle_right);
    surface.setTextColor(palette.fg,palette.bg);
    surface.setTextSize(0.83f);
    surface.drawString(wg02::label(wgState),left+94,top+11,&setupFont(false));
    surface.setTextSize(1);
    surface.fillRoundRect(left+100,top,44,22,11,on?0x0000:0x8410);
    if(on && !palette.bg) surface.drawRoundRect(left+100,top,44,22,11,0xC618);
    surface.fillCircle(left+(on?133:111),top+11,9,0xFFFF);
  }
  void menu(Item selected, Item active, bool artwork, const char* error,VolumeOverlay& overlay) {
    const auto wgState=wg02::status();
    if(wg02::saveFailed()) error="Could not save setting";
    if(inMenu && selected==menuCursor && wgState==lastState && error==lastError) return;
    refresh.page=Item::Count;
    auto& d=M5.Display;
    if (!inMenu) {
      d.fillScreen(displayTheme::colors().bg);
      text("Setup",12,15,true);
      text("A/C Select     B Apply / open     Hold B Exit",12,228);
    }
    for (unsigned i=0;i<unsigned(Item::Count);++i) {
      const auto item=Item(i);
      static_assert(39+int(Item::WireGuard)*24==wg02::rowY,"touch and drawing must agree");
      const int y=39+int(i)*24;
      if(item==Item::WireGuard) {
        if(!inMenu) text("WireGuard",16,y);
        if(!inMenu || wgState!=lastState || (menuCursor==item)!=(selected==item)) {
          const auto& palette=displayTheme::colors();
          if(auto* card=overlay.setupRow()) {
            paint(*card,0,0,wgState);
            card->pushSprite(158,y-11);
            d.waitDMA();
          } else paint(d,158,y-11,wgState);
          if(item==selected) d.drawFastHLine(158,y-11,144,palette.accent); // restore selected edge
        }
      } else if (!inMenu || (item==Item::Artwork && wasArtwork!=artwork)) {
        if (inMenu) d.fillRect(16,y-10,250,20,displayTheme::colors().bg);
        const char* label = item==Item::Theme?displayTheme::label():item==Item::Bluetooth?"Bluetooth (off)":item==Item::Speaker?
          "Internal Speaker":item==Item::Artwork?(artwork?"Album artwork On":"Album artwork Off"):item==Item::Network?"Wi-Fi":title(item);
        text(label,16,y);
        if (info(item)) text(">",285,y);
      }
      if (!inMenu || menuCursor!=selected) {
        if (item==selected || item==menuCursor)
          d.drawRoundRect(7,y-11,306,23,5,item==selected?displayTheme::colors().accent:displayTheme::colors().bg);
      }
      if (item!=Item::WireGuard && !info(item) && (!inMenu || active!=wasActive))
        d.fillCircle(290,y,4,item==active?displayTheme::colors().accent:displayTheme::colors().bg);
    }
    if (!inMenu || error!=lastError) {
      d.fillRect(8,196,304,20,displayTheme::colors().bg);
      if (error) text(error,12,206);
    }
    lastState=wgState;
    lastError=error;
    wasArtwork=artwork;
    wasActive=active;
    menuCursor=selected;
    inMenu=true;
  }
 private:
  wg02::Status lastState=wg02::Disabled;
  bool wasArtwork=false;
  Item wasActive=Item::Count;
  const char* lastError=nullptr;
};
} // namespace setupUi
