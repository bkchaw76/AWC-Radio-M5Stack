#include <Arduino.h>
#if !defined(CONFIG_BT_ALLOCATION_FROM_SPIRAM_FIRST) || !CONFIG_BT_ALLOCATION_FROM_SPIRAM_FIRST
#error "03.1.60 requires the verified custom Bluedroid SDK"
#endif
#include <atomic>
#include <new>
#include <soc/soc_memory_layout.h>
#include <WiFi.h>
#include <M5Unified.h>
#include <ArduinoJson.h>
#include <Preferences.h>
#include <esp_heap_caps.h>
#include <esp_system.h>
#include "BtOutputPolicy.h"
BtOutputPolicy awcOutput;
#include "AudioTools.h"
#include "AudioTools/Communication/AudioHttp.h"
#include "AudioTools/AudioCodecs/CodecAACHelix.h"
#include "AudioTools/Communication/A2DPStream.h"
#include "StationLogo.h"
#include "NowPlaying.h"
#include "Core2SpeakerPcm.h"
#include "SingaporeMetadata.h"
#include "VolumeOverlay.h"
#include "PeriodicReport.h"
#include "TouchTrace.h"
#include "Core2Buttons.h"
#include "SetupPanel.h"
#include "DisplayTheme.h"
#include "WifiManager.h"
#include "HttpScratch.h"
#include "HttpReceiveHealth.h"
#include <esp_bt.h>

static PeriodicReport report;
static TouchTrace touchTrace;
static radioWifi::Manager* wifiMenu=nullptr;
static radioWifi::Privacy wifiPrivacy;
// Nonzero ticket fences old HTTP, logo, UDP and decoder sessions.
static std::atomic<unsigned> wifiHold{0},httpAck{0},displayAck{0};
static std::atomic<bool> wifiLost{false};
static bool parked=false;
static bool btWasConnected=false;
static std::atomic<bool> netWanted{false};

static uint32_t pcmWriteUs=0;
static uint32_t pcmDelivered=0;
static SingaporeMetadata* singaporeMetadata=nullptr;
static bool decodeSingapore=false; // Decoder task only.
static uint32_t pcmCut=0, aacSessionStart=0;
static std::atomic<bool> singaporeLegacy{false};
enum class PlaybackOutput : uint8_t { Bluetooth, Speaker };
enum class SetupStatus : uint8_t { None, StartFailed, SaveFailed };
using SetupItem = setupUi::Item;
static std::atomic<bool> setupDetails{false};
static PlaybackOutput savedOutput=PlaybackOutput::Bluetooth;
static std::atomic<PlaybackOutput> playbackOutput{PlaybackOutput::Bluetooth};
static std::atomic<SetupItem> setupChoice{SetupItem::Bluetooth};
#if AWC_UDP_ARTWORK
static std::atomic<bool> artworkEnabled{false};
#endif
static std::atomic<SetupStatus> setupStatus{SetupStatus::None};
static std::atomic<bool> setupPage{false};
static std::atomic<bool> resumeNowPlaying{false};
static bool stationPcmPaused=false;
static Core2SpeakerPcm speakerPcm;
static std::atomic<bool> nowPlayingPage{false};
static std::atomic<unsigned> displayRevision{0};
static std::atomic<unsigned> stationRevision{0};

void awcAacFramePosition(uint32_t offset){
 if(decodeSingapore)
   singaporeMetadata->frame(aacSessionStart+offset,stationRevision.load(),singaporeLegacy.load());
}

static void observePcmCut(){
 const auto cut=audio_tools::awc_pcm_cut;
 if(cut!=pcmCut){
   pcmCut=cut;
   if(singaporeMetadata)singaporeMetadata->discardPcm();
 }
}
// The ring always contains signed 16-bit stereo frames in decoder order.
class RadioPcmOutput : public Print, public AudioInfoSupport {
 public:
  explicit RadioPcmOutput(A2DPStream& output) : output_(output) {}
  // Helix publishes format changes before writing the first frame in that format.
  void setAudioInfo(AudioInfo info) override { info_ = info; }
  AudioInfo audioInfo() override { return info_; }
  size_t write(uint8_t value) override { return write(&value, 1); }
  size_t write(const uint8_t* data, size_t len) override {
    const auto info = info_;
    const bool internal = playbackOutput.load() == PlaybackOutput::Speaker;
    if (info.channels != channels_ || info.sample_rate != rate_ || internal != internal_) {
      channels_ = info.channels;
      rate_ = info.sample_rate;
      internal_ = internal;
      Serial.printf("[PCM FORMAT] %d Hz, %d channels -> %s, %d bits\n",
                    rate_, channels_, internal ? "mono" : "stereo", info.bits_per_sample);
    }
    if (info.bits_per_sample != 16 || (info.channels != 1 && info.channels != 2)) return 0;
    if (internal) {
      const bool ready = speakerPcm.prepareRate(info.sample_rate);
      observePcmCut();
      if (!ready) return 0;
    }
    len -= len % (info.channels * sizeof(int16_t));
    if (info.channels == 2) {
      size_t consumed=0;
      while(consumed<len){
        size_t count=min(len-consumed,size_t(512));
        size_t written=timedWrite(data+consumed,count,internal);
        consumed+=written;
        if(written!=count)break;
      }
      if (info.bits_per_sample == 16 && nowPlayingPage.load(std::memory_order_relaxed)) {
        captureNowPlayingPcm(data, consumed, info.channels, info.sample_rate, displayRevision.load());
      }
      return consumed;
    }
    // Helix supplies complete 16-bit samples. Expand in bounded chunks.
    uint8_t stereo[512];
    size_t consumed = 0;
    while (consumed + 1 < len) {
      size_t samples = min((len - consumed) / 2, sizeof(stereo) / 4);
      for (size_t i = 0; i < samples; ++i) {
        const uint8_t* sample = data + consumed + 2*i;
        stereo[4*i] = stereo[4*i+2] = sample[0];
        stereo[4*i+1] = stereo[4*i+3] = sample[1];
      }
      size_t written = timedWrite(stereo, samples * 4, internal);
      consumed += (written / 4) * 2;
      if (written != samples * 4) break;
    }
    if (nowPlayingPage.load(std::memory_order_relaxed)) {
      captureNowPlayingPcm(data, consumed, 1, info.sample_rate, displayRevision.load());
    }
    return consumed;
  }
 private:
  size_t timedWrite(const uint8_t* data, size_t len, bool internal) {
    const uint32_t start = micros();
    const size_t n = internal ? speakerPcm.write(data, len) : output_.write(data, len);
    const uint32_t elapsed=micros()-start;
    pcmWriteUs += elapsed;
    if(!internal)audio_tools::awc_pacing.writeCost(elapsed);
    if (decodeSingapore && n) singaporeMetadata->wrotePcm(pcmDelivered);
    pcmDelivered += n;
    return n;
  }
  A2DPStream& output_;
  AudioInfo info_;
  int channels_ = 0, rate_ = 0;
  bool internal_ = false;
};

// Packet counters are internal. Only fixed arithmetic runs under this mux.
// All history, event and UART staging storage is in PSRAM.
static httpRx::Diagnostics* diagnostic=nullptr;
static httpRx::Meter rxMeter;
static portMUX_TYPE rxMux=portMUX_INITIALIZER_UNLOCKED;
static std::atomic<unsigned> rxSession{0};
using NetEvent=httpRx::Events;
static void httpMemory(NetEvent::Kind stage){
 constexpr uint32_t ram=MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT,ps=MALLOC_CAP_SPIRAM;
 diagnostic->events.post(stage,heap_caps_get_free_size(ram),heap_caps_get_minimum_free_size(ram),
    heap_caps_get_largest_free_block(ram),heap_caps_get_free_size(ps),heap_caps_get_largest_free_block(ps));
}
static void receiveMode(httpRx::Meter::Hold mode){
 portENTER_CRITICAL(&rxMux);
 rxMeter.enter(mode,millis());
 portEXIT_CRITICAL(&rxMux);
}
static void receiveSleep(uint32_t ms){
 const uint32_t start=millis();
 delay(ms);
 const uint32_t elapsed=millis()-start;
 portENTER_CRITICAL(&rxMux);
 rxMeter.woke(ms,elapsed);
 portEXIT_CRITICAL(&rxMux);
}

// URLStream uses Client::connect(host, port); bound that actual socket attempt.
class BoundedWiFiClient : public WiFiClient {
 public:
  int connect(const char* host,uint16_t port) override { return connect(host,port,1500); }
  int connect(IPAddress ip,uint16_t port) override { return connect(ip,port,1500); }
  int connect(const char* host,uint16_t port,int32_t timeout) override {
    stop();
    int32_t t=(timeout>0 && timeout<1500)?timeout:1500;
    IPAddress ip;
    diagnostic->events.post(NetEvent::TcpHost,unsigned(t));
    uint32_t started=millis();
    int result=ip.fromString(host)?WiFiClient::connect(ip,port,t):WiFiClient::connect(host,port,t);
    diagnostic->events.post(NetEvent::TcpDone,millis()-started,unsigned(result));
    return result;
  }
  int connect(IPAddress ip,uint16_t port,int32_t timeout) override {
    stop();
    int32_t t=(timeout>0 && timeout<1500)?timeout:1500;
    diagnostic->events.post(NetEvent::TcpIP,unsigned(t));
    uint32_t started=millis();
    int result=WiFiClient::connect(ip,port,t);
    diagnostic->events.post(NetEvent::TcpDone,millis()-started,unsigned(result));
    return result;
  }
};
static BoundedWiFiClient* httpClientPtr=nullptr;
static uint32_t recoveries=0;
static uint32_t pcmOutputUs=0;
static uint32_t decodeUs=0,decodeCalls=0,decodeAccepted=0,decodeMaxUs=0;
static uint32_t btLosses=0,btDownSince=0,maxCopyMs=0,microStalls=0;
static bool btConnectedThisBoot=false;
static radioWifi::RecoveryTimer recoveryTimer;
static constexpr uint32_t BT_RECONNECT_TIMEOUT_MS=60000;
static constexpr uint32_t DEAD_SOCKET_DEBOUNCE_MS=500;
static uint32_t deadSocketSinceMs=0;
static bool deadSocketPending=false;
static bool ready=false;
static URLStream* urlPtr=nullptr;

static AACDecoderHelix* aacPtr=nullptr;
static EncodedAudioStream* decoderPtr=nullptr;
static A2DPStream* a2dpPtr=nullptr;
static bool bluetoothStarted=false;
static bool switchOutput(PlaybackOutput next);
static bool saveOutput(PlaybackOutput output);
static void pausePcm();
static void resumePcm();
static int volumePercent=volumeUi::maxLevel;
static volumeUi::Preference volumePreference;
static displayTheme::Preference themePreference;
static std::atomic<bool> lightRequested{false};
static constexpr char themeKey[]="displayTheme";
static constexpr char volumeKey[]="volumePercent";
static std::atomic<uint32_t> volumeNotice{volumeUi::hidden};
static uint32_t lastTouchPoll=0;
static constexpr unsigned MAX_STATIONS=128;
static char (*stationUrls)[512]=nullptr;
static char* stationNames[MAX_STATIONS]={};
static unsigned stationCount=0;
static bool singaporeStation[MAX_STATIONS]={};
static std::atomic<unsigned> requestedStation{0};
static TaskHandle_t logoWorker=nullptr;
static constexpr char DEFAULT_STATION_NAME[]="Emotion 98.3";
static const char* DEFAULT_URL="http://192.168.8.8:8088/api/stations/Emotion%2098.3/stream?codec=aac&bitrate=128";
static void loadStationCatalog(JsonArray stations){
 if(!stationUrls) stationUrls=(char (*)[512])heap_caps_malloc(MAX_STATIONS*512,MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT);
 if(!stationUrls){Serial.println("[STATIONS] PSRAM allocation failed");return;}
 for(JsonObject item:stations){
   const char* name=item["name"];
   if(!name || !*name || stationCount>=MAX_STATIONS)continue;
   String url="http://192.168.8.8:8088/api/stations/";
   for(const unsigned char* p=(const unsigned char*)name;*p;++p){
     unsigned char c=*p;
     if((c>='a'&&c<='z')||(c>='A'&&c<='Z')||(c>='0'&&c<='9')||c=='-'||c=='_'||c=='.'||c=='~')url+=(char)c;
     else {char hex[4];snprintf(hex,sizeof(hex),"%%%02X",(unsigned)c);url+=hex;}
   }
   url+="/stream?codec=aac&bitrate=128";
   if(url.length()>=512)continue;
   size_t nameSize=strlen(name)+1;
   char* displayName=(char*)heap_caps_malloc(nameSize,MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT);
   if(displayName)memcpy(displayName,name,nameSize);
   stationNames[stationCount]=displayName;
   const char* category=item["category"];
   singaporeStation[stationCount]=item["native_stream"]==true &&
     category && strcmp(category,"Singapore Radio")==0;
   strlcpy(stationUrls[stationCount++],url.c_str(),512);
 }
 Serial.printf("[STATIONS] loaded=%u\n",stationCount);
}
static unsigned savedStation=MAX_STATIONS;
static unsigned saveCandidate=MAX_STATIONS;
static uint32_t candidateSince=0, candidatePcm=0;
static std::atomic<unsigned> streamStation{MAX_STATIONS};
static void restoreStation(){
 requestedStation=0;
 if(!stationCount)return;
 Preferences p;
 if(!p.begin("awc-radio",true))return;
 String saved=p.getString("lastStation","");
 p.end();
 for(unsigned i=0;i<stationCount;++i){
   if(saved==stationUrls[i]){
     requestedStation=i;savedStation=i;
     Serial.printf("[RESUME] restored station=%u/%u\n",i+1,stationCount);
     return;
   }
 }
 Serial.println("[RESUME] using first catalog station");
}
static void saveLastStation(bool playing){
 unsigned station=requestedStation.load();
 if(!playing || streamStation.load()!=station || station>=stationCount){
   saveCandidate=MAX_STATIONS;return;
 }
 if(station==savedStation)return;
 if(saveCandidate!=station){
   saveCandidate=station;candidateSince=millis();candidatePcm=pcmDelivered;return;
 }
 if(millis()-candidateSince<5000 || pcmDelivered-candidatePcm<44100u*4u)return;
 Preferences p;
 if(p.begin("awc-radio",false)){
   size_t n=p.putString("lastStation",stationUrls[station]);
   p.end();
   if(n==strlen(stationUrls[station])){
     savedStation=station;
     Serial.printf("[RESUME] saved station=%u/%u\n",station+1,stationCount);
   }
 }
 saveCandidate=MAX_STATIONS;
}
static void drawStationName(unsigned station){
 auto& display=M5.Display;
 const char* name=stationCount ? stationNames[station] : DEFAULT_STATION_NAME;
 display.fillScreen(displayTheme::colors().bg);
 if(!name)return;

 display.setFont(&fonts::Font0);
 display.setTextColor(displayTheme::colors().fg,displayTheme::colors().bg);
 display.setTextDatum(middle_center);
 int availableWidth=display.width()-16;
 int scale=4;
 display.setTextSize(scale);
 while(scale>1 && display.textWidth(name)>availableWidth){
   display.setTextSize(--scale);
 }

 char shortened[512];
 if(display.textWidth(name)>availableWidth){
   size_t length=strlen(name);
   memcpy(shortened,name,length+1);
   // Remove whole UTF-8 characters until the ellipsis fits.
   do{
     do{--length;}while(length>0 && (shortened[length]&0xC0)==0x80);
     memcpy(shortened+length,"...",4);
   }while(length>0 && display.textWidth(shortened)>availableWidth);
   name=shortened;
 }
 display.drawString(name,display.width()/2,display.height()/2);
}
static const char* outputName(PlaybackOutput output){
 return output==PlaybackOutput::Speaker?"Internal Speaker":"Bluetooth";
}
// Existing minimal controls if the display worker could not be started.
static void drawFallbackSetup(){
 auto& display=M5.Display;
 const auto selected=setupChoice.load();
 const auto active=playbackOutput.load();
 const auto status=setupStatus.load();
 display.fillScreen(displayTheme::colors().bg);
 display.setFont(&fonts::Font0);
 display.setTextDatum(middle_center);
 display.setTextColor(displayTheme::colors().fg,displayTheme::colors().bg);
 display.setTextSize(3);
 display.drawString(selected==SetupItem::Network?"Wi-Fi >":"Setup",display.width()/2,29);
 display.setTextSize(2);
 display.drawString("Audio output",display.width()/2,62);
 for(auto output : {PlaybackOutput::Bluetooth,PlaybackOutput::Speaker}){
   const int y=output==PlaybackOutput::Bluetooth?90:120;
   if(static_cast<unsigned>(output)==static_cast<unsigned>(selected))display.drawRoundRect(25,y-15,display.width()-50,30,5,displayTheme::colors().accent);
   display.drawString(outputName(output),display.width()/2,y);
   if(output==active)display.fillCircle(display.width()-43,y,4,displayTheme::colors().accent);
 }
#if AWC_UDP_ARTWORK
 if(selected==SetupItem::Artwork)display.drawRoundRect(25,136,display.width()-50,28,5,displayTheme::colors().accent);
 display.drawString(artworkEnabled.load()?"Album artwork On":"Album artwork Off",display.width()/2,150);
#endif
 if(selected==SetupItem::Theme)display.drawRoundRect(25,166,display.width()-50,28,5,displayTheme::colors().accent);
 display.drawString(displayTheme::label(),display.width()/2,180);
 constexpr int statusY=201;
 display.setTextSize(1);
 if(status==SetupStatus::StartFailed)display.drawString("Could not start requested output",display.width()/2,statusY);
 if(status==SetupStatus::SaveFailed)display.drawString("Could not save setting",display.width()/2,statusY);
 display.drawString("A/C Select   B Apply   Hold B Back",display.width()/2,212);
}
static void refreshSetup(){
 ++displayRevision;
 if(logoWorker)xTaskNotifyGive(logoWorker);
 else if(setupPage.load())drawFallbackSetup();
 else drawStationName(requestedStation.load());
}
// Network task grants one logo attempt only after closing the audio socket.
static std::atomic<unsigned> logoRequest{MAX_STATIONS},logoDone{MAX_STATIONS};
static MetadataPlaybackGate nowPlayingPlaybackGate(unsigned station, bool opening);

static void stationDisplayTask(void*){
 static setupUi::Panel panel;
 bool setupWasVisible=false, wifiWasVisible=false;
 unsigned pausedAt=0;
 StationLogo logo;
 VolumeOverlay volumeOverlay;
 unsigned logoStation=MAX_STATIONS, shownRevision=0;
 bool redraw=false;
 TickType_t lastWake=xTaskGetTickCount();
 for(;;){
   // The report consumer also needs a wakeup on metadata-disabled builds.
   TickType_t wait=pdMS_TO_TICKS(120);
   if(nowPlayingPage.load()){
     const TickType_t frameTicks=pdMS_TO_TICKS(spectrumFrameInterval);
     const TickType_t elapsed=xTaskGetTickCount()-lastWake;
     wait=elapsed<frameTicks?frameTicks-elapsed:1;
   }else{
     const uint32_t state=volumeNotice.load(std::memory_order_relaxed);
     if(state!=volumeUi::hidden){
       const TickType_t expiry=std::max<TickType_t>(1,pdMS_TO_TICKS(volumeUi::timeLeft(state,millis())));
       if(expiry<wait)wait=expiry;
     }
   }
   if(setupWasVisible && setupDetails.load()){
     const TickType_t remaining=pdMS_TO_TICKS(panel.remaining(millis()));
     if(remaining<wait)wait=remaining?remaining:1;
   }
   ulTaskNotifyTake(pdTRUE,wait);
   lastWake=xTaskGetTickCount();
   // Never acquire a UART lock on the PCM producer for periodic output.
   // One line per grant, outside LCD and SD transactions.
   report.service(Serial, [](){return micros();}, [](){
     const uint32_t end=millis();
     audio_tools::awc_pacing.completed(end);
     report.endFill=a2dpPtr->buffer().available();
     report.duration=end-report.started;
   });
   const unsigned ticket=wifiHold.load();
   if(ticket && pausedAt!=ticket){
     suspendNowPlayingNetwork();
     pausedAt=ticket;
     displayAck.store(ticket);
   }else if(!ticket && pausedAt){
     prepareNowPlayingMetadata();
     pausedAt=0;
   }
   const bool wifiVisible=wifiMenu->panel.visible.load();
   if(wifiVisible){
     wifiMenu->panel.draw();
     wifiWasVisible=true;
   }else if(wifiWasVisible){
     panel.leave();
     setupWasVisible=false;
     wifiWasVisible=false;
     redraw=true;
     shownRevision=displayRevision.load()-1;
   }
   bool pageRepainted=false;
   unsigned station=logoRequest.load();
   const unsigned grantRevision=displayRevision.load();
   // Use the requested palette even if a station grant arrived with a theme change.
   bool changedBeforeGrant=false;
   if(!ticket && station!=MAX_STATIONS && logoDone.load()!=station){
     if(requestedStation.load()==station){
       changedBeforeGrant=displayTheme::apply(lightRequested.load());
       if(!wifiVisible && !setupPage.load() && !nowPlayingPage.load() && shownRevision!=grantRevision){
         drawStationName(station);
         pageRepainted=true;
         shownRevision=grantRevision;
       }
       logoStation=logo.load(stationCount ? stationUrls[station] : DEFAULT_URL,
                             requestedStation,station,singaporeStation[station])?station:MAX_STATIONS;
       if(!wifiVisible && !setupPage.load() && !nowPlayingPage.load() && displayRevision.load()==grantRevision &&
          logoStation==station && requestedStation.load()==station){
         if(auto* image=logo.current())showStationLogo(*image);
         pageRepainted=true;
         shownRevision=grantRevision;
       }
       redraw=true;
     }
     logoDone.store(station,std::memory_order_release);
   }
   const unsigned revision=displayRevision.load();
   // SD or HTTP may have taken time. Sample again before painting.
   const bool themeChanged=displayTheme::apply(lightRequested.load()) || changedBeforeGrant;
   if(themeChanged){
     panel.leave();
     setupWasVisible=false;
     redraw=true;
   }
   const unsigned stationGeneration=stationRevision.load();
   station=requestedStation.load();
   const bool showingSetup=setupPage.load();
   const bool nowPlaying=!wifiVisible && !showingSetup && nowPlayingPage.load();
   const NowPlayingRequest request{displayRevision,revision,stationRevision,stationGeneration,
                                   requestedStation,station,nowPlayingPlaybackGate,
                                   singaporeStation[station]?singaporeMetadata:nullptr
#if AWC_UDP_ARTWORK
                                   ,artworkEnabled
#endif
                                   };
   if(wifiVisible){
     // Manager owns the LCD. Keep hidden metadata service until drained.
   }else if(showingSetup && request.current()){
     const auto choice=setupChoice.load();
     if(setupDetails.load() && setupUi::info(choice)){
       panel.show(choice,volumeOverlay);
     }else if(!setupWasVisible || shownRevision!=revision){
       const auto status=setupStatus.load();
       const char* error=status==SetupStatus::StartFailed?"Could not start requested output":
                         status==SetupStatus::SaveFailed?"Could not save setting":nullptr;
       bool art=false;
#if AWC_UDP_ARTWORK
       art=artworkEnabled.load();
#endif
       panel.menu(choice,static_cast<SetupItem>(playbackOutput.load()),art,error);
     }
     pageRepainted=!setupWasVisible || shownRevision!=revision;
     setupWasVisible=true;
   }else if(!showingSetup){
     if(setupWasVisible)panel.leave();
     setupWasVisible=false;
     if(!nowPlaying && (themeChanged || shownRevision!=revision) && request.current()){
       auto* image=logoStation==station ? logo.image() : nullptr;
       if(request.current()){
         if(image)showStationLogo(*image);
         else drawStationName(station);
         pageRepainted=true;
       }
     }
   }
   const char* name=stationCount ? stationNames[station] : DEFAULT_STATION_NAME;
   const bool redrawNowPlaying=redraw || shownRevision!=revision;
   serviceNowPlaying(request,stationCount ? stationUrls[station] : DEFAULT_URL,
                     name ? name : "",logoStation==station ? &logo : nullptr,
                     nowPlaying,redrawNowPlaying);
   if(!wifiVisible && request.current()){
     uint32_t state=volumeNotice.load(std::memory_order_relaxed);
     if(state!=volumeUi::hidden && !volumeUi::timeLeft(state,millis())){
       if(volumeNotice.compare_exchange_strong(state,volumeUi::hidden,std::memory_order_relaxed))
         state=volumeUi::hidden;
     }
     M5Canvas* backdrop=!nowPlaying && !showingSetup && logoStation==station ? logo.current() : nullptr;
     volumeOverlay.update(showingSetup?volumeUi::hidden:volumeUi::levelOf(state),backdrop,
                          pageRepainted || (nowPlaying && redrawNowPlaying));
   }
   redraw=false;
   shownRevision=revision;
 }
}
static void changeStation(int delta){
 touchTrace.action(stationCount<2?"ignored":(delta<0?"station-":"station+"));
 if(parked && !wifiHold.load()){
   parked=false;
   netWanted=playbackOutput.load()==PlaybackOutput::Speaker?speakerPcm.active():btWasConnected;
 }
 if(stationCount<2){Serial.printf("[STATION] tap=%c ignored, catalog count=%u\n",delta<0?'A':'C',stationCount);return;}
 unsigned next=(requestedStation.load()+stationCount+delta)%stationCount;
 stationPcmPaused=true;
 pausePcm();
 if(speakerPcm.active() && !speakerPcm.flush())Serial.println("[SPEAKER] station flush restart failed");
 requestedStation.store(next);
 ++stationRevision;
 ++displayRevision;
 if(logoWorker)xTaskNotifyGive(logoWorker);
 saveCandidate=MAX_STATIONS;
 if(!logoWorker)drawStationName(next);
 Serial.printf("[STATION] tap=%c requested=%u/%u %s\n",delta<0?'A':'C',next+1,stationCount,stationUrls[next]);
}
static void saveVolumeIfIdle(uint32_t now,bool held){
 const unsigned level=volumePercent;
 if(!volumePreference.due(level,now,held))return;
 Preferences p;
 bool saved=false;
 if(p.begin("awc-radio",false)){
   saved=p.getUChar(volumeKey,0xff)==level ||
         p.putUChar(volumeKey,static_cast<uint8_t>(level))==sizeof(uint8_t);
   p.end();
 }
 volumePreference.finished(level,now,saved);
 if(!saved)Serial.println("[VOLUME] could not save setting");
}
static void saveThemeIfIdle(uint32_t now,bool held){
 if(!themePreference.due(now,held))return;
 Preferences p;
 bool saved=false;
 const uint8_t value=themePreference.selected;
 if(p.begin("awc-radio",false)){
   saved=p.getUChar(themeKey,0xff)==value || p.putUChar(themeKey,value)==sizeof(value);
   p.end();
 }
 themePreference.finished(now,saved);
 if(!saved)Serial.println("[THEME] could not save setting");
}
static void serviceVolume(){
 uint32_t now=millis();
 if(now-lastTouchPoll<20) return;
 lastTouchPoll=now;
 M5.update();
 static Core2Buttons<m5::Touch_Class> radioButtons(M5.Touch);
 radioButtons.update(M5.getUpdateMsec(),now);
 if(!wifiMenu){
   if(radioButtons.BtnB.wasClicked()){
     void* memory=radioWifi::external(sizeof(radioWifi::Manager));
     if(memory){
       wifiMenu=new(memory) radioWifi::Manager{};
       wifiMenu->begin();
     }
   }
   return;
 }
 const bool managerVisible=wifiMenu->visible();
 if(wifiPrivacy.protect(managerVisible,M5.Touch.getCount()!=0,touchTrace)){
   // Never collect password coordinates, including the final release.
   // Already published reports predate this screen.
   if(managerVisible) wifiMenu->input(radioButtons.BtnA.wasClicked(),radioButtons.BtnC.wasClicked(),
                                     radioButtons.BtnB.wasClicked(),radioButtons.BtnB.wasHold());
   return;
 }
 if(!ready)return;
 touchTrace.sample(now,radioButtons);
 saveVolumeIfIdle(now,radioButtons.BtnA.isPressed() || radioButtons.BtnC.isPressed());
 saveThemeIfIdle(now,radioButtons.BtnB.isPressed());
 if(radioButtons.BtnB.wasHold()){
   setupDetails.store(false);
   if(setupPage.load()){
     touchTrace.action("exitSetup");
     nowPlayingPage.store(resumeNowPlaying.load());
     setupPage.store(false);
   }else{
     touchTrace.action("enterSetup");
     resumeNowPlaying=nowPlayingPage.load();
     nowPlayingPage.store(false);
     setupChoice.store(static_cast<SetupItem>(playbackOutput.load()));
     setupStatus.store(SetupStatus::None);
     volumeNotice.store(volumeUi::hidden,std::memory_order_relaxed);
     setupPage.store(true);
   }
   refreshSetup();
   return;
 }
 if(setupPage.load()){
   if(radioButtons.BtnA.wasClicked() || radioButtons.BtnC.wasClicked()){
     const bool back=radioButtons.BtnA.wasClicked();
     touchTrace.action(setupDetails.load()?(back?"page-":"page+"):(back?"menu-":"menu+"));
     auto choice=setupUi::step(setupChoice.load(),back,setupDetails.load());
     while(!logoWorker && setupUi::info(choice) && choice!=SetupItem::Network)choice=setupUi::step(choice,back,false);
     setupChoice.store(choice);
     setupStatus.store(SetupStatus::None);
     refreshSetup();
   }else if(radioButtons.BtnB.wasClicked()){
     const auto selected=setupChoice.load();
     if(selected==SetupItem::Network && !setupDetails.load()){
       touchTrace.action("wifi");
       wifiMenu->enter();
       return;
     }
     if(selected==SetupItem::Theme){
       touchTrace.action("theme");
       themePreference.toggle(now);
       lightRequested.store(themePreference.selected);
       if(!logoWorker)displayTheme::apply(themePreference.selected);
       setupStatus.store(SetupStatus::None);
       refreshSetup();
       return;
     }
     if(setupUi::info(selected)){
       touchTrace.action(setupDetails.load()?"back":"open");
       setupDetails.store(!setupDetails.load());
       refreshSetup();
       return;
     }
#if AWC_UDP_ARTWORK
     if(selected==SetupItem::Artwork){
       touchTrace.action("artwork");
       const bool enabled=!artworkEnabled.load();
       artworkEnabled.store(enabled);
       Preferences p;
       bool saved=false;
       if(p.begin("awc-radio",false)){
         saved=p.getBool("albumArtwork",false)==enabled || p.putBool("albumArtwork",enabled)==1;
         p.end();
       }
       setupStatus.store(saved?SetupStatus::None:SetupStatus::SaveFailed);
       refreshSetup();
       return;
     }
#endif
     const auto next=static_cast<PlaybackOutput>(selected);
     touchTrace.action(next==PlaybackOutput::Speaker?"speaker":"bluetooth");
     if(!switchOutput(next))setupStatus.store(SetupStatus::StartFailed);
     else setupStatus.store(saveOutput(next)?SetupStatus::None:SetupStatus::SaveFailed);
     refreshSetup();
   }
   return;
 }
 if(radioButtons.BtnA.wasClicked())changeStation(-1);
 else if(radioButtons.BtnC.wasClicked())changeStation(1);
 else if(radioButtons.BtnB.wasClicked() && logoWorker){
   touchTrace.action(nowPlayingPage.load()?"radio":"nowPlaying");
   nowPlayingPage.store(!nowPlayingPage.load());
   ++displayRevision;
   xTaskNotifyGive(logoWorker);
 }
 const int button=radioButtons.volumeStep(now);
 if(!button)return;
 touchTrace.action(button==1?"vol-":"vol+");
 int next=constrain(volumePercent+(button==1?-5:5),0,100);
 if(next!=volumePercent){
   volumePercent=next;
   if(playbackOutput.load()==PlaybackOutput::Speaker)speakerPcm.setVolume(volumePercent);
   else a2dpPtr->setVolume(volumePercent/100.0f);
   Serial.printf("[VOLUME] %d%%\n",volumePercent);
 }
 volumePreference.adjusted(now);
 const uint32_t previous=volumeNotice.exchange(volumeUi::notice(volumePercent,now),
                                               std::memory_order_relaxed);
 // Now Playing picks up the notice at its next spectrum frame.
 if(logoWorker && !nowPlayingPage.load() && volumeUi::levelOf(previous)!=unsigned(volumePercent))
   xTaskNotifyGive(logoWorker);
}
struct MediaSnapshot {
 esp_a2d_audio_state_t state;
 uint32_t tsMs;
 uint32_t sequence;
 uint32_t connectionGeneration;
 uint32_t startedGeneration;
 bool connected;
};
static portMUX_TYPE mediaMux=portMUX_INITIALIZER_UNLOCKED;
static uint32_t btConnectEdges=0,btRetired=0;
static MediaSnapshot media={ESP_A2D_AUDIO_STATE_STOPPED,0,0,0,0,false};
// Passive copies only. The display never reads mutable library pointers.
static setupUi::Peer statusPeer;
void awcStatusName(const uint8_t* address,const char* name){
 portENTER_CRITICAL(&mediaMux);
 statusPeer.remember(address,name);
 portEXIT_CRITICAL(&mediaMux);
}
void awcStatusAddress(const uint8_t* address){
 portENTER_CRITICAL(&mediaMux);
 statusPeer.connection(address);
 portEXIT_CRITICAL(&mediaMux);
}
setupUi::RadioLink setupUi::cachedLink(){
 RadioLink result{};
 result.enabled=esp_bt_controller_get_status()==ESP_BT_CONTROLLER_STATUS_ENABLED;
 portENTER_CRITICAL(&mediaMux);
 result.peer=statusPeer;
 result.connected=media.connected;
 portEXIT_CRITICAL(&mediaMux);
 result.output=outputName(playbackOutput.load());
 return result;
}
static void onA2dpConnectionState(esp_a2d_connection_state_t state){
 const bool connected=state==ESP_A2D_CONNECTION_STATE_CONNECTED;
 const uint32_t now=millis();
 portENTER_CRITICAL(&mediaMux);
 if(connected && !awcOutput.live()){
   portEXIT_CRITICAL(&mediaMux);
   return;
 }
 if(connected && !media.connected) ++btConnectEdges;
 if(!connected && media.connected && !awcOutput.enabled()) ++btRetired;
 if(connected || media.connected){
   // A CONNECTED event opens a generation. Link and audio events arrive
   // in order on the same Bluetooth task.
   media.connected=connected;
   if(connected)++media.connectionGeneration;
   media.state=ESP_A2D_AUDIO_STATE_STOPPED;
   media.startedGeneration=0;
   media.tsMs=now;
   ++media.sequence;
 }
 portEXIT_CRITICAL(&mediaMux);
}
static void onA2dpAudioState(esp_a2d_audio_state_t state,void*){
 const uint32_t now=millis();
 portENTER_CRITICAL(&mediaMux);
 if(media.connected){
   media.state=state;
   media.startedGeneration=state==ESP_A2D_AUDIO_STATE_STARTED?media.connectionGeneration:0;
   media.tsMs=now;
   ++media.sequence;
 }
 portEXIT_CRITICAL(&mediaMux);
}
static MediaSnapshot readMedia(){
 portENTER_CRITICAL(&mediaMux);
 MediaSnapshot snap=media;
 portEXIT_CRITICAL(&mediaMux);
 return snap;
}
static bool mediaStarted(const MediaSnapshot& snap,uint32_t generation){
 return snap.connected && snap.state==ESP_A2D_AUDIO_STATE_STARTED &&
        snap.connectionGeneration==generation && snap.startedGeneration==generation;
}
remote::LinkSample remote::sampleLink(){
 portENTER_CRITICAL(&mediaMux);
 const LinkSample sample{btConnectEdges,media.connected,mediaStarted(media,media.connectionGeneration),
                         awcOutput.attempts.load(),btRetired};
 portEXIT_CRITICAL(&mediaMux);
 return sample;
}
static bool streamActive=false, codecStarted=false, wrapperStarted=false;
static uint32_t lastAudioMs=0,lastRetryMs=0,lastLogMs=0,bytesCopied=0;

static const char* mediaName(esp_a2d_audio_state_t state){
 switch(state){
 case ESP_A2D_AUDIO_STATE_STARTED: return "STARTED";
 case ESP_A2D_AUDIO_STATE_STOPPED: return "STOPPED";
 case ESP_A2D_AUDIO_STATE_REMOTE_SUSPEND: return "SUSPEND";
 default: return "UNKNOWN";
 }
}
static MediaSnapshot sampleMedia(){
 auto snap=readMedia();
 static uint32_t previous=UINT32_MAX;
 if(previous!=snap.sequence){
   previous=snap.sequence;
   Serial.printf("[%u] [A2DP] media=%s event=%u observed=%u\n",(unsigned)snap.tsMs,mediaName(snap.state),(unsigned)snap.sequence,(unsigned)millis());
 }
 return snap;
}
template<class Sink> static void memoryLine(Sink& sink,const char* stage){
 sink.printf("[%s] internal free=%u int_min=%u largest=%u PSRAM free=%u largest=%u\n",stage,
 (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT),
 (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT),
 (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT),
 (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM),
 (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM));

}
static void mem(const char* stage){memoryLine(Serial,stage);}
// Single producer HTTP task, single consumer decoder. One pending session
// boundary at a time; reconnect can open before old compressed data drains.
static constexpr uint32_t NET_CAP=262144;
static constexpr uint32_t RECOVERY_PREFILL=32768;
static_assert(NET_CAP && !(NET_CAP & (NET_CAP-1)), "AAC ring capacity must be a power of two");
static_assert(RECOVERY_PREFILL <= NET_CAP, "AAC prefill must fit in the ring");
static bool recoveryPrefill=true; // startup and recovery prefill, decoder task only
static uint8_t* netData=nullptr;
static std::atomic<uint32_t> nh{0},nt{0},netBytes{0},netRecoveries{0},boundaryAt{0},stackFree{0};
static std::atomic<bool> netOnline{false},boundary{false},stationBoundary{false};
static uint32_t netFill(){return nh.load(std::memory_order_acquire)-nt.load(std::memory_order_acquire);}

// Best-effort UI traffic observes playback signals without owning audio state.
static std::atomic<unsigned> uiPcmFill{0};
static std::atomic<uint32_t> uiSampleAt{0},uiStableSince{0};

static MetadataPlaybackGate nowPlayingPlaybackGate(unsigned station, bool opening){
 const uint32_t now=millis();
 const uint32_t stableSince=uiStableSince.load();
 // A metadata exchange spends at most 500ms on the socket (about 8 kB of
 // AAC at 128 kbps). Keep ~1.5s compressed on open and abort near ~1s.
 MetadataPlaybackGate gate{nullptr,netFill(),opening?24576u:16384u,
                           uiPcmFill.load(),opening?3072u:2048u,0};
 if(!nowPlayingPage.load())gate.reason="page-closed";
 else if(requestedStation.load()!=station || streamStation.load()!=station)gate.reason="station-changing";
 else if(!netOnline.load() || !netWanted.load())gate.reason="stream-offline";
 else if(boundary.load())gate.reason="stream-boundary";
 else if(!stableSince || int32_t(now-stableSince)<750)gate.reason="playback-warmup";
 else if(int32_t(now-uiSampleAt.load())>250)gate.reason="pcm-sample-stale";
 else if(gate.compressed>NET_CAP)gate.reason="compressed-sample-invalid";
 else if(gate.compressed<gate.compressedRequired)gate.reason="compressed-buffer";
 else if(gate.pcm<gate.pcmRequired)gate.reason="pcm-buffer";
 else if(opening && (gate.rssi=WiFi.RSSI())<-70)gate.reason="wifi-signal";
 return gate;
}

static void sampleDisplayAudio(bool playing, uint32_t now){
 if(!nowPlayingPage.load() || !playing){uiStableSince=0;return;}
 if(now-uiSampleAt.load()<80)return;
 uiPcmFill=a2dpPtr->buffer().available();
 uiSampleAt=now;
 if(!uiStableSince.load())uiStableSince=now;
}

// Only awc-http touches the client and parser. Sample small counters from
// loopTask, keeping printf and its stack use off the HTTP receive path.
static RadioChunks radioChunks;
struct RadioRxStats {
 std::atomic<unsigned> gap{0}, poll{0}, readUs{0}, ring{0}, fence{0};
 std::atomic<unsigned> phase{0}, idle{0}, left{0}, raw{0}, cause{0};
 unsigned backlog=0;
 bool offered=false;
 uint32_t previous=0; // time after the previous receive call, HTTP task only

 static void peak(std::atomic<unsigned>& field,unsigned value){
   unsigned old=field.load(std::memory_order_relaxed);
   while(value>old && !field.compare_exchange_weak(old,value,std::memory_order_relaxed)){}
 }
 static const char* name(unsigned p){
   static const char* const names[]={"plain","size","data","crlf","trailers","end","bad","full","boundary","off"};
   return p<sizeof(names)/sizeof(names[0])?names[p]:"?";
 }
 void pause(unsigned state){
   previous=0;
   phase.store(state);
   idle.store(0);
   raw.store(0);
   left.store(0);
 }
 void log(){
   report.printf("[HTTP RX] state=%s idle_ms=%u raw=%u left=%u gap_ms=%u poll_us=%u read_us=%u full=%u boundary=%u\n",
     name(phase.load()),idle.load(),raw.load(),left.load(),gap.exchange(0),
     poll.exchange(0),readUs.exchange(0),ring.exchange(0),fence.exchange(0));
   unsigned c=cause.exchange(0);
   if(c)report.printf("[HTTP CAUSE] state=%s raw=%u tcp=%u wifi=%u\n",
     name(c&15u),(c>>8)&65535u,(c>>4)&1u,(c>>5)&1u);
 }
};
static RadioRxStats radioRx;

// Count progress on framing as transport activity, never as AAC. Return
// only HTTP body bytes to the existing positioned metadata stripper.
static __attribute__((noinline)) size_t pollRadio(uint8_t* buf,size_t capacity,uint32_t& last){
 const uint32_t now=millis();
 if(radioRx.previous)RadioRxStats::peak(radioRx.gap,now-radioRx.previous);
 const uint32_t before=radioChunks.framingBytes();
 const uint32_t start=micros();
 const int avail=urlPtr->available();
 radioRx.offered=avail>0;
 const uint32_t polled=micros();
 const size_t wire=avail>0?urlPtr->readBytes(buf,min((size_t)avail,capacity)):0;
 const uint32_t finished=micros();
 radioRx.previous=millis();
 if(wire || radioChunks.framingBytes()!=before)last=radioRx.previous;
 RadioRxStats::peak(radioRx.poll,polled-start);
 RadioRxStats::peak(radioRx.readUs,finished-polled);
 radioRx.phase.store(unsigned(radioChunks.phase()));
 radioRx.left.store(radioChunks.remaining());
 radioRx.raw.store(radioChunks.phase()==RadioChunks::Phase::Plain?
   (avail>int(wire)?unsigned(avail)-unsigned(wire):0u):radioChunks.pending());
 // Reconstruct available() before the parser consumed framing/body.
 // No second socket probe, even on a one-byte CR/LF fragment.
 radioRx.backlog=radioChunks.phase()==RadioChunks::Phase::Plain?
   (avail>0?unsigned(avail):0u):radioChunks.pending()+wire+(radioChunks.framingBytes()-before);
 radioRx.idle.store(radioRx.previous-last);
 return wire;
}

static HttpScratch* httpScratch=nullptr;
static void networkTask(void* storage){
 auto& chunk=static_cast<HttpScratch*>(storage)->bytes;
 bool opened=false,deadPending=false;
 bool sessionSingapore=false,sessionLegacy=false;
 uint32_t last=0,deadSince=0,retry=0,attempts=0;
 unsigned pausedAt=0;
 unsigned currentStation=requestedStation.load();
 unsigned preparedStation=MAX_STATIONS;
 for(;;){
   uint32_t now=millis();
   const unsigned ticket=wifiHold.load();
   if(ticket || !netWanted.load()){
     receiveMode(httpRx::Meter::Off);
     if(opened){
       radioRx.pause(9);
       urlPtr->end();httpClientPtr->stop();opened=false;netOnline=false;
       // If an earlier boundary is pending, no new data has been published.
       if(!boundary.load()){boundaryAt=nh.load();boundary=true;}
     }
     if(ticket && pausedAt!=ticket){
       if(!boundary.load()){boundaryAt=nh.load();boundary=true;}
       pausedAt=ticket;
       httpAck.store(ticket);
     }
     delay(20);continue;
   }
   unsigned nextStation=requestedStation.load();
   if(currentStation!=nextStation && !boundary.load()){
     if(opened){urlPtr->end();httpClientPtr->stop();}
     opened=false;netOnline=false;currentStation=nextStation;
     boundaryAt=nh.load();stationBoundary=true;boundary.store(true,std::memory_order_release);retry=now-500;
     receiveMode(httpRx::Meter::Off);
     diagnostic->events.post(NetEvent::Station,currentStation+1,stationCount);
   }
   if(!opened){
     if(now-retry<500){delay(10);continue;}
     if(WiFi.status()!=WL_CONNECTED){
       wifiLost=true; // loopTask owns the existing ten-second cooldown
       delay(200);continue;
     }
     if(preparedStation!=currentStation){
       if(boundary.load()){receiveMode(httpRx::Meter::Boundary);receiveSleep(5);continue;}
       receiveMode(httpRx::Meter::Off);
       if(logoWorker){
         logoDone.store(MAX_STATIONS);
         logoRequest.store(currentStation);
         xTaskNotifyGive(logoWorker);
         // Do not open audio until the logo worker has released its socket and buffers.
         while(logoDone.load(std::memory_order_acquire)!=currentStation && !wifiHold.load())delay(10);
         if(wifiHold.load())continue;
       }
       preparedStation=currentStation;
       if(requestedStation.load()!=currentStation || !netWanted.load())continue;
     }
     uint32_t started=millis();
     rxSession.store(++attempts);
     diagnostic->events.post(NetEvent::Open,attempts,stationCount?currentStation+1:0,started);
     httpMemory(NetEvent::BeforeHeap);
     const char* stream=stationCount?stationUrls[currentStation]:DEFAULT_URL;
     sessionSingapore=singaporeMetadata && singaporeStation[currentStation];
     if(sessionSingapore){
       auto& request=singaporeMetadata->requestUrl;
       strlcpy(request,stream,sizeof(request));
       strlcat(request,"&awc_icy=1",sizeof(request));
       stream=request;
     }
     radioChunks.reset(false);
     radioRx.pause(9);
     opened=urlPtr->begin(stream,"*/*");
     if(opened && sessionSingapore){
       uint32_t interval=0;
       const char* header=urlPtr->httpRequest().reply().get("X-AWC-ICY-Interval");
       sessionLegacy=!header;
       if(header && !SingaporeMetadata::parseInterval(header,interval))opened=false;
       singaporeMetadata->open(interval,attempts);
       diagnostic->events.post(NetEvent::Singapore,!opened?0:sessionLegacy?1:2,interval,
                               attempts,currentStation+1,stationRevision.load());
     }
     stackFree=uxTaskGetStackHighWaterMark(nullptr);
     diagnostic->events.post(NetEvent::Result,attempts,millis()-started,opened,stackFree.load());
     httpMemory(NetEvent::AfterHeap);
     streamStation.store(opened?currentStation:MAX_STATIONS);
     netOnline=opened;last=retry=millis();deadPending=false;
     if(!opened){
       urlPtr->end();httpClientPtr->stop();
       httpMemory(NetEvent::CleanupHeap);
       delay(3000);
     }
     continue;
   }
   // Wait for decoder reset before publishing bytes of the next session.
   // Opening the connection itself overlaps draining the old session.
   uint32_t h=nh.load(std::memory_order_relaxed),free=NET_CAP-(h-nt.load(std::memory_order_acquire));
   const bool waiting=boundary.load();
   if(waiting || free<sizeof(chunk)){
     if(waiting)++radioRx.fence;else ++radioRx.ring;
     radioRx.pause(waiting?8:7);
     receiveMode(waiting?httpRx::Meter::Boundary:httpRx::Meter::Full);
     last=now;deadPending=false;receiveSleep(5);continue;
   }
   receiveMode(httpRx::Meter::Receiving);
   const size_t wire=pollRadio(chunk,sizeof(chunk),last);
   const size_t n=sessionSingapore?singaporeMetadata->strip(chunk,wire,h):wire;
   now=millis();
   if(wire){last=now;deadPending=false;}
   if(wifiHold.load())continue;
   if(n){
     uint32_t pos=h&(NET_CAP-1),first=min((uint32_t)n,NET_CAP-pos);
     memcpy(netData+pos,chunk,first);memcpy(netData,chunk+first,n-first);
     if(sessionSingapore)singaporeLegacy.store(sessionLegacy,std::memory_order_relaxed);
     nh.store(h+n,std::memory_order_release);netBytes.fetch_add(n);
   }
   portENTER_CRITICAL(&rxMux);
   rxMeter.poll(millis(),radioRx.backlog,n);
   portEXIT_CRITICAL(&rxMux);
   // A valid final chunk or broken framing ends this response even on a
   // persistent socket. Use the same 500 ms dead-response grace period.
   bool dead=radioChunks.terminal() || (!wire && !httpClientPtr->connected() && !radioRx.offered);
   if(dead){if(!deadPending){deadPending=true;deadSince=now;}}
   else deadPending=false;
   if((deadPending && now-deadSince>=500)||now-last>=5000||WiFi.status()!=WL_CONNECTED){
     const int pending=httpClientPtr->available();
     radioRx.cause.store(0x80000000u | unsigned(radioChunks.phase()) |
       (httpClientPtr->connected()?16u:0u) | (WiFi.status()==WL_CONNECTED?32u:0u) |
       ((pending>0?unsigned(pending):0u)&65535u)<<8);
     radioRx.pause(9);
     receiveMode(httpRx::Meter::Off);
     diagnostic->events.post(NetEvent::Recovery,dead,now-last,netFill(),attempts,now);
     urlPtr->end();httpClientPtr->stop();opened=false;netOnline=false;netRecoveries.fetch_add(1);
     boundaryAt=nh.load();boundary=true;retry=millis()-500;
   }
   stackFree=uxTaskGetStackHighWaterMark(nullptr);
   receiveSleep(wire?1:5);
 }
}
static bool resetCodec(){
 if(codecStarted){aacPtr->end();codecStarted=false;}
 bool ok=wrapperStarted?aacPtr->begin():decoderPtr->begin();
 wrapperStarted=wrapperStarted||ok;codecStarted=ok;return ok;
}
// Sample only from loopTask on the existing statistics tick. These tasks
// persist across output changes. Report absent tasks as -1, never loopTask.
static int btStackMinimum(const char* name){
 TaskHandle_t task=xTaskGetHandle(name);
 return task?int(uxTaskGetStackHighWaterMark(task)):-1;
}
static void logBluetoothStacks(uint32_t now,const MediaSnapshot& link){
 static uint32_t last=0, generation=0;
 if(!mediaStarted(link,link.connectionGeneration) ||
    (generation==link.connectionGeneration && now-last<60000))return;
 generation=link.connectionGeneration;
 last=now;
 report.printf("[BT STACK] gen=%u min_free_bytes ctrl=%d btc=%d btu=%d hci=%d app=%d\n",
               unsigned(generation),btStackMinimum("btController"),btStackMinimum("BTC_TASK"),
               btStackMinimum("BTU_TASK"),btStackMinimum("hciT"),btStackMinimum("BtAppT"));
}

static bool startBluetooth(){
 if(bluetoothStarted)return true;
 auto cfg=a2dpPtr->defaultConfig(TX_MODE);
 cfg.name="VAPPEBY Portable";
 // The UI must remain available even if the selected receiver is off.
 cfg.wait_for_connection=false;
 cfg.auto_reconnect=true;
 cfg.tx_write_timeout_ms=1000;
 // Keep full-ring polling and the loopTask delay. delay(0) still reschedules.
 cfg.delay_ms=0;
 audio_tools::awc_a2dp_connection_observer=onA2dpConnectionState;
 a2dpPtr->source().set_on_audio_state_changed(onA2dpAudioState,nullptr);
 mem("before A2DP begin");
 bluetoothStarted=a2dpPtr->begin(cfg);
 mem("after A2DP begin");
 if(!bluetoothStarted){
   Serial.println("[A2DP] begin failed");
   return false;
 }
 WiFi.setSleep(true);
 a2dpPtr->setVolume(volumePercent/100.0f);
 return true;
}
static void pausePcm(){
 audio_tools::awc_pacing.interrupt();
 audio_tools::awc_pcm_pause();
 audio_tools::awc_pcm_discard_ring();
 a2dpPtr->clear();
 observePcmCut();
 uiStableSince=0;
}
static void resumePcm(){
 if(stationPcmPaused || wifiHold.load() || parked)return;
 if(playbackOutput.load()==PlaybackOutput::Speaker){
   if(speakerPcm.active())audio_tools::awc_pcm_resume(audio_tools::AwcPcmReader::Speaker);
 }else if(bluetoothStarted){
   audio_tools::awc_pcm_resume(audio_tools::AwcPcmReader::Bluetooth);
 }
}
static bool switchOutput(PlaybackOutput next){
 const auto current=playbackOutput.load();
 if(next==current && (next==PlaybackOutput::Speaker?speakerPcm.active():bluetoothStarted))
   return true;
 pausePcm();
 if(next==PlaybackOutput::Speaker){
   if(!speakerPcm.begin(volumePercent)){
     Serial.println("[OUTPUT] Internal Speaker start failed");
     resumePcm();
     return false;
   }
 }else{
   // Release the speaker task and DMA before allocating Bluetooth on first use.
   const bool restoreSpeaker=speakerPcm.active();
   speakerPcm.end();
   if(!startBluetooth()){
     if(restoreSpeaker && !speakerPcm.begin(volumePercent))
       Serial.println("[OUTPUT] Could not restore Internal Speaker");
     netWanted=!wifiHold.load() && !parked && speakerPcm.active();
     resumePcm();
     return false;
   }
   a2dpPtr->setVolume(volumePercent/100.0f);
 }
 // Retire the media generation synchronously. The source task owns all
 // link commands, including cancellation of a connection still in flight.
 awcOutput.select(next==PlaybackOutput::Bluetooth);
 if(next==PlaybackOutput::Speaker){
   onA2dpConnectionState(ESP_A2D_CONNECTION_STATE_DISCONNECTED);
   awcStatusAddress(nullptr);
 }
 playbackOutput.store(next);
 if(bluetoothStarted)awcWakeSource();
 // Intentional output changes never count as Bluetooth outages.
 btWasConnected=false;
 btConnectedThisBoot=false;
 recoveryTimer.deferred=false;
 btDownSince=0;
 uiStableSince=0;
 netWanted=!wifiHold.load() && !parked && (next==PlaybackOutput::Speaker || netWanted.load() || readMedia().connected);
 resumePcm();
 Serial.printf("[OUTPUT] %s\n",outputName(next));
 return true;
}
static bool saveOutput(PlaybackOutput output){
 Preferences prefs;
 if(!prefs.begin("awc-radio",false))return false;
 const uint8_t value=static_cast<uint8_t>(output);
 const bool saved=prefs.getUChar("audioOutput",0xff)==value ||
                  prefs.putUChar("audioOutput",value)==sizeof(value);
 prefs.end();
 return saved;
}
namespace radioWifi {
void wakeDisplay(){
 if(logoWorker)xTaskNotifyGive(logoWorker);
 else if(wifiMenu->panel.visible.load())wifiMenu->panel.draw();
 else if(ready && setupPage.load())drawFallbackSetup();
}
void suspendRadio(){
 static unsigned next=0;
 if(!++next) ++next;
 stationPcmPaused=true;
 netWanted=false;
 wifiHold.store(next);
 pausePcm();
 if(speakerPcm.active() && !speakerPcm.flush())Serial.println("[WIFI] speaker flush failed");
 if(!logoWorker){
   suspendNowPlayingNetwork();
   displayAck.store(next);
 }
 wakeDisplay();
}
bool released(){
 return workersReady(wifiHold,httpAck,displayAck,boundary);
}
void releaseRadio(bool play){
 // stationPcmPaused stays true until normal .54 prefill and output readiness.
 ++stationRevision;
 ++displayRevision;
 parked=!play;
 wifiLost=false;
 wifiHold.store(0);
 if(!logoWorker)prepareNowPlayingMetadata();
 netWanted=canResume(play,true,playbackOutput.load()==PlaybackOutput::Speaker ?
                     speakerPcm.active():btWasConnected,false);
 wakeDisplay();
}
} // namespace radioWifi

void setup(){
 Serial.begin(115200);
 AudioLogger::instance().begin(Serial, AudioLogger::Warning);
 Serial.println("AudioTools AAC 03.1.60 - AAC-LC 128kbps - BT Output + TLS Profiling Stage A");
 Serial.printf("[BOOT] reset reason=%d\n", (int)esp_reset_reason());

 mem("setup entry");
 auto m5cfg=M5.config();
 m5cfg.internal_spk=true;
 m5cfg.internal_mic=false;
 m5cfg.internal_imu=false;
 mem("before M5.begin");
 M5.begin(m5cfg);
 // Keep the Core2 pins and amplifier callback from M5Unified. Limit DMA
 // memory so the built-in speaker can run with an initialized BT stack.
 auto speakerConfig=M5.Speaker.config();
 // Use the same downstream gain the speaker limiter budgets for.
 speakerConfig.magnification=Core2SpeakerDsp::mixerMagnification;
 speakerConfig.dma_buf_len=128;
 speakerConfig.dma_buf_count=4;
 speakerConfig.task_pinned_core=1;
 M5.Speaker.config(speakerConfig);
 mem("after M5.begin");
 Serial.printf("[TOUCH] enabled=%d\n",(int)M5.Touch.isEnabled());
 Preferences p;
 p.begin("awc-radio",true);
 savedOutput=p.getUChar("audioOutput",0)==static_cast<uint8_t>(PlaybackOutput::Speaker)                         ?PlaybackOutput::Speaker:PlaybackOutput::Bluetooth;
 volumePercent=volumeUi::restoredLevel(p.getUChar(volumeKey,volumeUi::maxLevel));
 volumePreference.saved=volumePercent;
 themePreference.restore(p.getUChar(themeKey,0));
 lightRequested.store(themePreference.selected);
 displayTheme::apply(themePreference.selected);
#if AWC_UDP_ARTWORK
 artworkEnabled.store(p.getBool("albumArtwork",false));
#endif
 p.end();
 void* memory=radioWifi::external(sizeof(radioWifi::Manager));
 if(!memory){
   M5.Display.fillScreen(displayTheme::colors().bg);
   M5.Display.setTextColor(displayTheme::colors().fg,displayTheme::colors().bg);
   M5.Display.drawString("Low memory. B to retry Wi-Fi",8,90,&setupFont(false));
   return;
 }
 wifiMenu=new(memory) radioWifi::Manager{};
 Serial.printf("[WIFI MEM] PSRAM state=%u\n",unsigned(sizeof(*wifiMenu)));
 wifiMenu->begin();
}

static bool allowManualTls();

bool radioWifi::bootRadio(Bootstrap& boot,JsonArray stations){
 const bool retry=boot.state==Startup::Failed;
 const bool ok=boot.run([&](Bootstrap::Stage stage)->bool{
   if(stage==Bootstrap::Catalogue){
     loadStationCatalog(stations);
     return stationCount!=0;
   }
   if(stage==Bootstrap::Bind){
     mem("WiFi connected (modem sleep enabled)");
     for(unsigned i=0;i<stationCount;++i){
       if(!singaporeStation[i])continue;
       void* storage=heap_caps_malloc(sizeof(SingaporeMetadata),MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT);
       if(storage)singaporeMetadata=new (storage) SingaporeMetadata;
       else {Serial.println("[SG TEXT] PSRAM allocation failed");return false;}
       break;
     }
     restoreStation();
     drawStationName(requestedStation.load());
     prepareNowPlayingMetadata();
     mem("before A2DP constructor");
     static A2DPStream a2dp;
     mem("after A2DP constructor");
     mem("before URLStream constructor");
     static BoundedWiFiClient httpClient;
     httpClientPtr=&httpClient;
     httpClient.setTimeout(3);
     static URLStream url(httpClient);
     url.setTimeout(3000);
     url.httpRequest().awcReader=&radioChunks;
     mem("after URLStream constructor");
     static AACDecoderHelix aac;
     mem("after Helix constructor");
     static RadioPcmOutput pcm(a2dp);
     aac.addNotifyAudioChange(pcm);
     static EncodedAudioStream decoder((Print*)&pcm,&aac);
     mem("after decoder constructor");
     url.setPowerSave(true);
     url.setConnectionClose(true);
     Serial.printf("WiFi IP=%s RSSI=%d\n",WiFi.localIP().toString().c_str(),WiFi.RSSI());
     urlPtr=&url;
     aacPtr=&aac;
     decoderPtr=&decoder;
     a2dpPtr=&a2dp;
     return true;
   }
   if(stage==Bootstrap::Buffers){
     if(!netData)netData=(uint8_t*)heap_caps_malloc(NET_CAP,MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT);
     if(!netData || !esp_ptr_external_ram(netData) || !esp_ptr_external_ram(netData+NET_CAP-1)){
       heap_caps_free(netData);
       netData=nullptr;
       Serial.println("[NET] PSRAM allocation failed");
       return false;
     }
     Serial.printf("[NET] PSRAM verified: %u bytes; PSRAM free=%u bytes\n",
                   (unsigned)NET_CAP,(unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
     if(!diagnostic){
       void* area=radioWifi::external(sizeof(httpRx::Diagnostics));
       if(!area){Serial.println("[NET] HTTP diagnostics PSRAM allocation failed");return false;}
       diagnostic=new(area) httpRx::Diagnostics;
     }
     if(!HttpScratch::prepare(httpScratch,
           [](size_t n){return heap_caps_malloc(n,MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT);},
           [](uint8_t* p){return esp_ptr_external_ram(p);},
           [](uint8_t* p){heap_caps_free(p);})){
       Serial.println("[NET] HTTP scratch PSRAM allocation failed");
       return false;
     }
     if(!audio_tools::awc_pcm_init()){
       Serial.println("[PCM] PSRAM allocation failed");
       return false;
     }
     Serial.printf("[PCM] Shared PSRAM ring capacity=%u bytes\n",(unsigned)a2dpPtr->buffer().size());
     return true;
   }
   if(stage==Bootstrap::Output){
     if(!switchOutput(savedOutput)){
       // Explicit Speaker must never implicitly initialize the controller.
       if(savedOutput==PlaybackOutput::Speaker || !switchOutput(PlaybackOutput::Speaker))return false;
     }
     Serial.printf("[VOLUME] %d%% - hold A/C to adjust\n",volumePercent);
     return true;
   }
   if(stage==Bootstrap::Codec){
     if(!resetCodec()){Serial.println("[AAC] decoder init failed");return false;}
     return true;
   }
   if(stage!=Bootstrap::Workers)return false;
   if(retry)prepareNowPlayingMetadata(); // reopen a socket closed on partial startup
   // A saved speaker output can already want the stream. Keep the HTTP task
   // idle until the logo worker is published, so it cannot skip the first logo.
   const bool startupWantsNetwork=netWanted.load();
   netWanted.store(false);
   if(!diagnostic || !httpScratch || xTaskCreatePinnedToCore(networkTask,"awc-http",4096,httpScratch,1,nullptr,0)!=pdPASS){
     netWanted.store(startupWantsNetwork);
     Serial.println("[NET] task creation failed");
     return false;
   }
   lastLogMs=millis();
   mem("after network task");
   if(xTaskCreatePinnedToCore(stationDisplayTask,"awc-logo",6144,nullptr,1,&logoWorker,0)!=pdPASS){
     logoWorker=nullptr;
     Serial.println("[LOGO] task unavailable; displaying station names");
   }
   if(logoWorker){
     constexpr size_t capacity=4608; // PSRAM, one deferred event including per-state rows
     auto storage=static_cast<char*>(heap_caps_malloc(capacity,MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT));
     if(storage)report.attach(storage,capacity);
     else Serial.println("[STAT] PSRAM unavailable, periodic reports disabled");
   }
   netWanted.store(startupWantsNetwork,std::memory_order_release);
   wifiMenu->playbackReady=allowManualTls;
   ready=true;
   return true;
 });
 // A failed bootstrap has no HTTP/display worker to close the UDP socket.
 if(!ok && boot.next>Bootstrap::Bind)suspendNowPlayingNetwork();
 return ok;
}
// loopTask alone owns these playback flags and the health history. Recheck
// them at Test Connection too, before the next decoder iteration.
static httpRx::Context receiveContext(const MediaSnapshot& link){
 const bool bt=playbackOutput.load()==PlaybackOutput::Bluetooth;
 const bool stopped=!ready || parked ||
    (bt && !netWanted.load() && !link.connected && !btConnectedThisBoot && !wifiHold.load());
 const bool changing=requestedStation.load()!=streamStation.load() && netOnline.load();
 const bool waiting=bt && !mediaStarted(link,link.connectionGeneration);
 const auto mode=httpRx::classify(stopped,stationBoundary.load() || changing,
   boundary.load(),waiting,!netOnline.load() || !netWanted.load() || wifiHold.load() || wifiLost.load(),
   stationPcmPaused || recoveryPrefill);
 return {mode,rxSession.load(),stationRevision.load(),bt?link.connectionGeneration*2+1:0};
}

static bool allowManualTls(){
 const auto live=receiveContext(readMedia());
 const auto fill=netFill();
 const auto& history=diagnostic->monitor.history;
 return history.allows(live,millis(),fill,NET_CAP) && live.same(receiveContext(readMedia()));
}

static void serviceHealth(const MediaSnapshot& link,uint32_t now){
 auto& monitor=diagnostic->monitor;
 auto& trace=diagnostic->trace;
 monitor.observe(receiveContext(link));
 const bool sample=monitor.due(now);
 if(sample){
   portENTER_CRITICAL(&rxMux);
   const uint32_t stamp=millis();
   const auto counts=rxMeter.take(stamp);
   portEXIT_CRITICAL(&rxMux);
   monitor.finish(stamp,netFill(),counts);
   now=stamp;
 }
 if(wifiMenu->testing()) trace.phase(monitor.latest,now,wifiMenu->tlsPhase(),sample);
 else if(trace.active){
   // A short attempt can finish before even one full sampling period. Take
   // a non-destructive partial snapshot, without resetting the rate gate.
   httpRx::Sample end=monitor.latest;
   if(!sample && now!=monitor.origin){
     portENTER_CRITICAL(&rxMux);
     now=millis();
     rxMeter.account(now);
     end.net=rxMeter.totals;
     portEXIT_CRITICAL(&rxMux);
     end.at=now;end.span=now-monitor.origin;end.used=monitor.consumed-monitor.base;
     end.key=monitor.current;end.mixed=monitor.mixed;
     end.fill=netFill();end.reserveMs=monitor.history.reserve(end.fill);
     end.deficitMs=monitor.history.deficit;
   }
   trace.complete(end,now);
 }
 if(sample) trace.follow(monitor.latest,now);
}

static void publishHealth(){
 if(!report.idle())return;
 if(diagnostic->events.print(report) || diagnostic->trace.print(report)) report.publishEvent();
 else touchTrace.publish(report);
}
void loop(){
 serviceVolume();
 if(ready && wifiMenu->testing() && !diagnostic->trace.active){
   auto before=diagnostic->monitor.latest;
   before.fill=netFill();
   before.reserveMs=diagnostic->monitor.history.reserve(before.fill);
   diagnostic->trace.begin(before,millis());
 }
 if(bluetoothStarted && awcOutput.needsWake())awcWakeSource();
 if(!ready){
   if(wifiMenu){wifiMenu->tick(false);wifiMenu->emitTls(nullptr);}
   delay(10);
   return;
 }
 if(wifiLost.load() && !wifiHold.load()){
   if(WiFi.status()==WL_CONNECTED)wifiLost=false;
   else wifiMenu->recover();
 }
 touchTrace.finishPoll();
 const auto link=sampleMedia();
 const bool usingBluetooth=playbackOutput.load()==PlaybackOutput::Bluetooth;
 const bool btConnected=bluetoothStarted && link.connected;
 if(usingBluetooth && awcOutput.live() && btConnected!=btWasConnected){
   btWasConnected=btConnected;
   Serial.printf("[A2DP] %s\n",btConnected?"Reconnected":"Disconnected");
   if(!btConnected){
     ++btLosses;btDownSince=millis();
     netWanted=false;
     pausePcm();
   }else{
     netWanted=!wifiHold.load() && !parked;
     resumePcm();
   }
 }
 // A successful connection arms recovery for this boot and clears the outage.
 // With the speaker still off after a reboot, auto-reconnect can keep waiting.
 if(usingBluetooth && awcOutput.live()){
   if(btConnected)btConnectedThisBoot=true;
   if(recoveryTimer.due(wifiMenu->intentional(),btConnected,btConnectedThisBoot,
                                      millis(),btDownSince,BT_RECONNECT_TIMEOUT_MS) &&
            !a2dpPtr->isConnected()){
     Serial.println("[BT RECOVERY] Disconnected for 60 seconds; rebooting");
     Serial.flush();
     ESP.restart();
     return;
   }
 }
 const bool outputReady=usingBluetooth?btConnected:speakerPcm.active();
 // A2DP transport can start with an empty PCM ring. Leave netWanted tied
 // to the connection so HTTP can fill the AAC ring while media starts.
 const bool decodeReady=usingBluetooth?btConnected && mediaStarted(link,link.connectionGeneration):outputReady;
 const bool hasBoundary=boundary.load(std::memory_order_acquire);
 const bool discardEndedSession=stationPcmPaused || stationBoundary.load() || !decodeReady;
 if(hasBoundary && (discardEndedSession || nt.load()==boundaryAt.load())){
   // The producer holds the new session behind boundary until reset succeeds.
   if(discardEndedSession)nt.store(boundaryAt.load(),std::memory_order_release);
   if(resetCodec()){
     if(singaporeMetadata)singaporeMetadata->resetSession();
     aacSessionStart=nt.load(std::memory_order_relaxed);
     stationBoundary=false;
     recoveryPrefill=true;
     Serial.println("[BUFFER] Waiting for 32768 bytes after recovery");
     boundary.store(false,std::memory_order_release);
   }
 }
 // Drain an old session even if it ended before reaching the prefill target.
 if(recoveryPrefill && !boundary.load() && netOnline.load() && netFill()>=RECOVERY_PREFILL){
   recoveryPrefill=false;
   Serial.printf("[BUFFER] Ready: %u bytes\n",(unsigned)netFill());
 }
 if(!wifiHold.load() && !parked && stationPcmPaused && outputReady && !boundary.load() && !recoveryPrefill &&
    netOnline.load() && streamStation.load()==requestedStation.load()){
   stationPcmPaused=false;
   resumePcm();
 }
 auto& pacing=audio_tools::awc_pacing;
 bool timedBt=false;
 if(!stationPcmPaused && decodeReady && codecStarted && (!recoveryPrefill || boundary.load())){
   uint32_t t=nt.load(std::memory_order_relaxed);
   uint32_t available=nh.load(std::memory_order_acquire)-t;
   if(available && (!usingBluetooth || mediaStarted(readMedia(),link.connectionGeneration))){
     uint8_t chunk[384];
     uint32_t n=min(available,(uint32_t)sizeof(chunk));
     uint32_t pos=t&(NET_CAP-1),first=min(n,NET_CAP-pos);
     memcpy(chunk,netData+pos,first);memcpy(chunk+first,netData,n-first);
     uint32_t start=millis();
     timedBt=usingBluetooth && !recoveryPrefill && !boundary.load() && netOnline.load();
     if(usingBluetooth)pacing.beginDecode(timedBt,link.connectionGeneration,link.sequence);
     uint32_t decodeStart=micros();
     pcmWriteUs=0;
     decodeSingapore=singaporeMetadata && singaporeStation[requestedStation.load()];
     decodeAccepted+=decoderPtr->write(chunk,n);
     uint32_t cost=micros()-decodeStart;
     if(timedBt)pacing.decoded(cost,pcmWriteUs);
     pcmOutputUs+=pcmWriteUs;
     decodeUs+=cost; ++decodeCalls; if(cost>decodeMaxUs)decodeMaxUs=cost;
     nt.store(t+n,std::memory_order_release);bytesCopied+=n;
     diagnostic->monitor.consumed+=n;
     uint32_t elapsed=millis()-start;
     if(elapsed>maxCopyMs)maxCopyMs=elapsed;
     if(elapsed>=200 && usingBluetooth && mediaStarted(readMedia(),link.connectionGeneration))++microStalls;
   }
 }
 if(usingBluetooth && (!timedBt || !netFill() || boundary.load()))pacing.interrupt();
 streamActive=netOnline.load();recoveries=netRecoveries.load();
 const auto mediaNow=sampleMedia();
 const bool playing=outputReady && (!usingBluetooth || mediaStarted(mediaNow,link.connectionGeneration))
                    && streamActive && !stationPcmPaused && !boundary.load() && !recoveryPrefill;
 if(singaporeMetadata && decodeReady && singaporeStation[requestedStation.load()])
   singaporeMetadata->advance(audio_tools::awc_pcm_played.load(std::memory_order_acquire));
 saveLastStation(playing);
 uint32_t now=millis();
 sampleDisplayAudio(playing,now);
 wifiMenu->tick(playing);
 serviceHealth(mediaNow,millis());
 report.collect();
 if(now-lastLogMs>=5000 && report.idle()){
   // Freeze the interval before formatting. The consumer never reads
   // live interval counters while emitting this snapshot.
   auto pcm=audio_tools::awc_pcm_snapshot();
   const uint32_t reportStart=micros();
   const unsigned reportFill=a2dpPtr->buffer().available();
   if(usingBluetooth)pacing.beginLog();
   report.printf("[STAT] %u B/s RSSI=%d active=%d bt=%d media=%s recoveries=%u uptime=%u\n",(unsigned)((uint64_t)bytesCopied*1000/(now-lastLogMs)),WiFi.RSSI(),streamActive,btConnected,mediaName(mediaNow.state),(unsigned)recoveries,(unsigned)now);
   report.printf("[NET] rx=%u B/s fill=%u/%u boundary=%d stack_free=%u\n",(unsigned)((uint64_t)netBytes.exchange(0)*1000/(now-lastLogMs)),(unsigned)netFill(),(unsigned)NET_CAP,(int)boundary.load(),(unsigned)stackFree.load());
   radioRx.log();
   auto& interval=diagnostic->monitor.interval;
   interval.print(report,"period",diagnostic->trace.sequence,0,wifiMenu->testing()?wifiMenu->tlsPhase():"idle");
   interval=httpRx::Sample{};
   report.printf("[HTTP DROP] event=%u trace=%u\n",diagnostic->events.lost.load(),diagnostic->trace.dropped);
   if(usingBluetooth){
     report.printf("[BT STAT] losses=%u max_copy_ms=%u slow_copies=%u pace=%u/%u/%u/%u/%u/%u\n",
       (unsigned)btLosses,(unsigned)maxCopyMs,(unsigned)microStalls,
       (unsigned)pacing.gapMs,(unsigned)pacing.writeUs,(unsigned)pacing.nonOutputUs,
       (unsigned)pacing.logMs,(unsigned)pcm.shortages.ageMs,(unsigned)pcm.shortages.duringLog);
   }else{
     report.printf("[BT STAT] losses=%u max_copy_ms=%u slow_copies=%u\n",(unsigned)btLosses,(unsigned)maxCopyMs,(unsigned)microStalls);
   }
   report.printf("[BT OUTPUT] attempts=%u requested=%u generation=%u\n",
     unsigned(awcOutput.attempts.load()),unsigned(awcOutput.enabled()),unsigned(awcOutput.applied.load()));
   if(usingBluetooth && (pcm.underruns || pcm.short_writes))uiStableSince=0;
   report.printf("[PCM] fill=%u/%u min=%d calls=%u underruns=%u missing_bytes=%u max_gap_ms=%u max_read_ms=%u short_writes=%u dropped_bytes=%u\n",reportFill,(unsigned)a2dpPtr->buffer().size(),pcm.calls?(int)pcm.min_fill:-1,(unsigned)pcm.calls,(unsigned)pcm.underruns,(unsigned)pcm.missing,(unsigned)pcm.max_gap,(unsigned)pcm.max_read,(unsigned)pcm.short_writes,(unsigned)pcm.dropped);
   if(!usingBluetooth){
     const auto speaker=speakerPcm.snapshot();
     if(speaker.underruns || speaker.enqueueFailures)uiStableSince=0;
     report.printf("[SPEAKER] queued_blocks=%u/2 underruns=%u enqueue_failures=%u "
                   "source_rail_frames=%u limited_frames=%u\n",
                   speaker.queued,(unsigned)speaker.underruns,(unsigned)speaker.enqueueFailures,
                   (unsigned)speaker.sourceRailFrames,(unsigned)speaker.limitedFrames);
     speakerPcm.reportMixer(report);
   }
   report.printf("[AAC PERF] calls=%u accepted=%u total_us=%u max_us=%u output_us=%u non_output_us=%u\n",(unsigned)decodeCalls,(unsigned)decodeAccepted,(unsigned)decodeUs,(unsigned)decodeMaxUs,(unsigned)pcmOutputUs,(unsigned)(decodeUs>=pcmOutputUs?decodeUs-pcmOutputUs:0));
   decodeCalls=decodeAccepted=decodeUs=decodeMaxUs=pcmOutputUs=0;
   maxCopyMs=0;lastLogMs=now;bytesCopied=0;memoryLine(report,"runtime");
   if(usingBluetooth && playing)logBluetoothStacks(now,mediaNow);
   report.printf("[REPORT] prev=%u span_ms=%u fill=%u/%u fmt_us=%u send_max_us=%u errors=%u\n",
     (unsigned)report.started,(unsigned)report.duration,(unsigned)report.startFill,(unsigned)report.endFill,
     (unsigned)report.formatUs,(unsigned)report.maxSendUs,(unsigned)report.errors);
   if(usingBluetooth){
     const auto& u=pcm.shortages;
     report.printf("[PACE] polls=%u post_ms=%d short_at=%u fill=%u since_end_ms=%d refill_at=%u wait_ms=%u\n",
       (unsigned)pacing.maxPolls,int(pacing.afterReport),(unsigned)u.at,(unsigned)u.occupancy,
       int(u.sinceEnd),(unsigned)pacing.refillAt,(unsigned)pacing.refillMs);
   }
   const uint32_t cost=micros()-reportStart;
   pacing.endLog(usingBluetooth?cost/1000:0);
   report.publish(now,reportFill,cost);
 }else if(report.idle() && !wifiMenu->emitTls(&report)){
   publishHealth();
 }
 report.grant();
 delay(outputReady?1:20);
}
