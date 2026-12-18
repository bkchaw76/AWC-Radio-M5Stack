#include <Arduino.h>
#if !defined(CONFIG_BT_ALLOCATION_FROM_SPIRAM_FIRST) || !CONFIG_BT_ALLOCATION_FROM_SPIRAM_FIRST
#error "03.1.56 requires the verified custom Bluedroid SDK"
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
#include "AudioTools.h"
#include "AudioTools/Communication/AudioHttp.h"
#include "AudioTools/AudioCodecs/CodecAACHelix.h"
#include "AudioTools/Communication/A2DPStream.h"
#include "StationLogo.h"
#include "CarouselPanel.h"
#include "NowPlaying.h"
#include "Core2SpeakerPcm.h"
#include "SingaporeMetadata.h"
#include "VolumeOverlay.h"
#include "PeriodicReport.h"
#include "RadioTelemetry.h"
#include "PageWindow.h"
#include "PageTiming.h"
#include <esp_netif.h>

static std::atomic<uint32_t> nt{0};
// Count driver-delivered data only. No frame inspection or ownership change.
namespace radioHealth {
std::atomic<unsigned> rxBytes{0},pausedBytes{0},pauseMs{0},pageStart{0},pageSession{0},pageRevision{0};
std::atomic<unsigned> pageBudget{0},pageFloor{0};
std::atomic<bool> paging{false};
std::atomic<unsigned> quiet{0};
static portMUX_TYPE pauseLock=portMUX_INITIALIZER_UNLOCKED;
static radioBt::PageGate gate;
static radioBt::PageGate snapshotGate(){
  portENTER_CRITICAL(&pauseLock);
  const auto copy=gate;
  portEXIT_CRITICAL(&pauseLock);
  return copy;
}
static unsigned requestQuiet(unsigned now,unsigned rate){
  portENTER_CRITICAL(&pauseLock);
  const unsigned id=gate.begin(now,rate);
  quiet=id;
  portEXIT_CRITICAL(&pauseLock);
  return id;
}
static bool acknowledge(unsigned id,unsigned written){
  portENTER_CRITICAL(&pauseLock);
  const bool ok=gate.acknowledge(id,millis(),written);
  portEXIT_CRITICAL(&pauseLock);
  return ok;
}
static bool commitQuiet(unsigned id,unsigned fill,unsigned n){
  portENTER_CRITICAL(&pauseLock);
  const bool ok=gate.commit(id,millis(),pageBudget.load(),fill,pageFloor.load(),n);
  portEXIT_CRITICAL(&pauseLock);
  return ok;
}
static void stopQuiet(unsigned id){
  if(!id)return;
  portENTER_CRITICAL(&pauseLock);
  if(gate.stop(id,millis(),nt.load()))quiet=0;
  portEXIT_CRITICAL(&pauseLock);
}
void releasePage(){
  stopQuiet(quiet.load());
  paging.store(false);
}
}
extern "C" esp_err_t __real_esp_netif_receive(esp_netif_t*,void*,size_t,void*);
extern "C" esp_err_t __wrap_esp_netif_receive(esp_netif_t* n,void* b,size_t len,void* token){
  radioHealth::rxBytes.fetch_add(unsigned(len),std::memory_order_relaxed);
  return __real_esp_netif_receive(n,b,len,token);
}
#include "TouchTrace.h"
#include "Core2Buttons.h"
#include "SetupPanel.h"
#include "DisplayTheme.h"
#include "WifiManager.h"
#include "wg/RadioSocket.h"
#include <esp_bt.h>

static PeriodicReport report;
static std::atomic<bool> lanTrial{false};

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
static std::atomic<unsigned> wgCut{0},wgCutAck{0};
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

// URLStream uses Client::connect(host, port); bound that actual socket attempt.
class BoundedWiFiClient : public WiFiClient {
 public:
  int connect(const char* host,uint16_t port) override { Serial.println("[TCP] host/2"); return connect(host,port,1500); }
  int connect(IPAddress ip,uint16_t port) override { Serial.println("[TCP] ip/2"); return connect(ip,port,1500); }
  int connect(const char* host,uint16_t port,int32_t timeout) override {
    stop();
    int32_t t=(timeout>0 && timeout<1500)?timeout:1500;
    IPAddress ip;
    Serial.printf("[TCP] host/3 timeout=%ld\n",(long)t);
    uint32_t started=millis();
    if(!host || (!wg02::publicHost(host,port) &&
       (strcmp(host,"192.168.8.8") || port!=8088 || !wg02::isLan())))return 0;
    int result=ip.fromString(host)?connect(ip,port,t):WiFiClient::connect(host,port,t);
    Serial.printf("[TCP] host/3 duration_ms=%u result=%d\n",(unsigned)(millis()-started),result);
    return result;
  }
  int connect(IPAddress ip,uint16_t port,int32_t timeout) override {
    stop();
    int32_t t=(timeout>0 && timeout<1500)?timeout:1500;
    Serial.printf("[TCP] ip/3 timeout=%ld\n",(long)t);
    uint32_t started=millis();
    const auto address=ntohl(uint32_t(ip));
    if(port==80?!wg02::publicAddress(address):(!wg02::isLan() || !wg02::radio(address,port)))return 0;
    int result=WiFiClient::connect(ip,port,t);
    if(result){
      const auto peer=remoteIP();
      if(uint32_t(peer)!=uint32_t(ip) || remotePort()!=port || uint32_t(localIP())!=uint32_t(WiFi.localIP())){stop();return 0;}
      Serial.printf("[ROUTE] WiFi peer=%u.%u.%u.%u:%u\n",peer[0],peer[1],peer[2],peer[3],unsigned(port));
    }
    Serial.printf("[TCP] ip/3 duration_ms=%u result=%d\n",(unsigned)(millis()-started),result);
    return result;
  }
};
static BoundedWiFiClient* httpClientPtr=nullptr;
static uint32_t recoveries=0;
static uint32_t pcmOutputUs=0;
static uint32_t decodeUs=0,decodeCalls=0,decodeAccepted=0,decodeMaxUs=0;
static uint32_t btLosses=0,maxCopyMs=0,microStalls=0;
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
// One verified external allocation on both the boot and retry paths.
struct RadioWorkspace {
  carousel::Channel carouselUi;
  radioBt::DeliveryWatch delivery;
  radioWifi::Manager manager;
  TouchTrace trace;
  uint32_t lastInput=0,pollMax=0,pollLate=0;
  setupUi::Panel panel;
  char* names[MAX_STATIONS]{};
  bool singapore[MAX_STATIONS]{};
};
static RadioWorkspace* workspace=nullptr;
static unsigned stationCount=0;
static bool createManager(){
 if(workspace)return true;
 void* memory=radioWifi::external(sizeof(RadioWorkspace));
 if(!memory)return false;
 workspace=new(memory) RadioWorkspace{};
 wifiMenu=&workspace->manager;
 return true;
}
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
   workspace->names[stationCount]=displayName;
   const char* category=item["category"];
   workspace->singapore[stationCount]=item["native_stream"]==true &&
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
 const char* name=stationCount ? workspace->names[station] : DEFAULT_STATION_NAME;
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
 if(selected==SetupItem::Version){
   display.setTextDatum(middle_left);
   display.drawString("Firmware version",20,62);
   display.setTextDatum(middle_right);
   display.drawString(setupUi::firmwareVersion,300,62);
   display.drawRoundRect(9,48,302,28,5,displayTheme::colors().accent);
   display.setTextDatum(middle_center);
 }else display.drawString("Audio output",display.width()/2,62);
 for(auto output : {PlaybackOutput::Bluetooth,PlaybackOutput::Speaker}){
   const int y=output==PlaybackOutput::Bluetooth?90:120;
   if(static_cast<unsigned>(output)==static_cast<unsigned>(selected))display.drawRoundRect(25,y-15,display.width()-50,30,5,displayTheme::colors().accent);
   display.drawString(outputName(output),display.width()/2,y);
   if(output==active)display.fillCircle(display.width()-43,y,4,displayTheme::colors().accent);
 }
 if(selected==SetupItem::WireGuard)display.drawRoundRect(25,136,display.width()-50,28,5,displayTheme::colors().accent);
 display.setTextDatum(middle_left);
 display.drawString(wg02::settingLabel(wg02::enabled()),31,150);
 display.setTextDatum(middle_right);
 display.setTextSize(1);
 display.drawString(wg02::label(wg02::status()),display.width()-31,150);
 display.setTextSize(2);
 display.setTextDatum(middle_center);
#if AWC_UDP_ARTWORK
 if(selected==SetupItem::Artwork)display.drawRoundRect(25,163,display.width()-50,22,5,displayTheme::colors().accent);
 display.drawString(artworkEnabled.load()?"Album artwork On":"Album artwork Off",display.width()/2,174);
#endif
 if(selected==SetupItem::Theme)display.drawRoundRect(25,186,display.width()-50,22,5,displayTheme::colors().accent);
 display.drawString(displayTheme::label(),display.width()/2,197);
 constexpr int statusY=213;
 display.setTextSize(1);
 if(status==SetupStatus::StartFailed)display.drawString("Could not start requested output",display.width()/2,statusY);
 if(status==SetupStatus::SaveFailed)display.drawString("Could not save setting",display.width()/2,statusY);
 display.drawString("A/C Select   B Apply   Hold B Back",display.width()/2,230);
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

static carousel::Health displayHealth(uint32_t now);
static void stationDisplayTask(void*){
 auto& panel=workspace->panel;
 bool setupWasVisible=false, wifiWasVisible=false;
 unsigned pausedAt=0;
 StationLogo startupLogo;
 StationLogo* logo=&startupLogo;
 auto& control=workspace->carouselUi;
 auto* strip=carousel::Panel<MAX_STATIONS>::create();
 unsigned resolved=0,plainRevision=0;
 bool previewWasVisible=false;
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
   if(strip && strip->showing){
     const TickType_t remaining=pdMS_TO_TICKS(strip->wait(millis()));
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
   // Accept just the two local test commands, at most one bounded line
   // per poll. The normal USB serial output is still owned by the UI task.
   static radioBt::LanTrial trial;
   static unsigned serialAt=0;
   if(millis()-serialAt>=100){
     serialAt=millis();
     for(unsigned i=0;i<16 && Serial.available()>0;++i){
       const int c=Serial.read();
       if(c<0)break;
       const int mode=trial.accept(char(c));
       if(mode)lanTrial.store(mode==100);
     }
   }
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
   auto sel=control.read();
   unsigned station=logoRequest.load();
   const unsigned grantRevision=displayRevision.load();
   // Use the requested palette even if a station grant arrived with a theme change.
   bool changedBeforeGrant=false;
   if(!ticket && station!=MAX_STATIONS && logoDone.load()!=station){
     // A confirmed preview has no HTTP logo work. Release the HTTP worker
     // immediately. The LCD owner restores the full canvas after zoom-out.
     if(requestedStation.load()==station && control.sdOnly.load()!=station){
       changedBeforeGrant=displayTheme::apply(lightRequested.load());
       if(!wifiVisible && !setupPage.load() && !nowPlayingPage.load() && !sel.shown(millis()) && shownRevision!=grantRevision){
         drawStationName(station);
         pageRepainted=true;
         shownRevision=grantRevision;
       }
       radioHealth::mark(radioHealth::Station);
       logoStation=logo->load(stationCount ? stationUrls[station] : DEFAULT_URL,
                             requestedStation,station,workspace->singapore[station])?station:MAX_STATIONS;
       if(strip && station<stationCount)strip->loaded(station);
       if(!wifiVisible && !setupPage.load() && !nowPlayingPage.load() && !sel.shown(millis()) && displayRevision.load()==grantRevision &&
          logoStation==station && requestedStation.load()==station){
         if(auto* image=logo->current())showStationLogo(*image);
         pageRepainted=true;
         shownRevision=grantRevision;
       }
       redraw=true;
     }
     logoDone.store(station,std::memory_order_release);
   }
   const unsigned revision=displayRevision.load();
   // SD or HTTP may have taken time. Sample again before painting.
   sel=control.read();
   const bool themeChanged=displayTheme::apply(lightRequested.load()) || changedBeforeGrant;
   if(themeChanged){
     if(strip)strip->reset();
     panel.leave();
     setupWasVisible=false;
     redraw=true;
   }
   const unsigned stationGeneration=stationRevision.load();
   station=requestedStation.load();
   const bool showingSetup=setupPage.load();
   const bool nowPlaying=!wifiVisible && !showingSetup && nowPlayingPage.load();
   const uint32_t paintAt=millis();
   const bool preview=!wifiVisible && !showingSetup && !nowPlaying && sel.shown(paintAt);
   const bool restore=previewWasVisible && !preview;
   previewWasVisible=preview;
   if(!preview && strip)strip->dismiss();
   if(!ticket && station<stationCount && control.sdOnly.load()==station &&
      sel.switches!=resolved && !sel.moving(paintAt)){
     // Exactly once per confirmation, even if the HTTP route isn't ready.
     // A cold miss may only use the original SD asset and name fallback.
     const bool hit=strip && strip->promote(logo,logoStation,station);
     const bool ok=hit || logo->load(stationUrls[station],requestedStation,station,
                                   workspace->singapore[station],true);
     if(strip && !hit)strip->loaded(station);
     logoStation=ok?station:MAX_STATIONS;
     resolved=sel.switches;
     redraw=true;
     shownRevision=revision-1;
   }
   const NowPlayingRequest request{displayRevision,revision,stationRevision,stationGeneration,
                                   requestedStation,station,nowPlayingPlaybackGate,
                                   workspace->singapore[station]?singaporeMetadata:nullptr
#if AWC_UDP_ARTWORK
                                   ,artworkEnabled
#endif
                                   };
   if(wifiVisible){
     // Manager owns the LCD. Keep hidden metadata service until drained.
   }else if(showingSetup && request.current()){
     const auto choice=setupChoice.load();
     const auto* bluetooth=radioBt::screen();
     if(bluetooth && bluetooth->open){
       panel.devices(*bluetooth);
     }else if(setupDetails.load() && setupUi::info(choice)){
       panel.show(choice,volumeOverlay);
     }else{
       const auto status=setupStatus.load();
       const char* error=status==SetupStatus::StartFailed?"Could not start requested output":
                         status==SetupStatus::SaveFailed?"Could not save setting":nullptr;
       bool art=false;
#if AWC_UDP_ARTWORK
       art=artworkEnabled.load();
#endif
       panel.menu(choice,static_cast<SetupItem>(playbackOutput.load()),art,error,volumeOverlay,bluetooth);
     }
     pageRepainted=!setupWasVisible || shownRevision!=revision;
     setupWasVisible=true;
   }else if(!showingSetup){
     if(setupWasVisible)panel.leave();
     setupWasVisible=false;
     if(preview && request.current()){
       if(strip){
         auto health=displayHealth(paintAt);
         // During an intentional switch there is no live PCM to protect.
         if(sel.closing && control.stationPaused.load())health={health.aac,health.pcm,false,true,
                         radioHealth::paging.load() || radioHealth::negotiating.load() || wifiHold.load()!=0};
         pageRepainted=strip->paint(sel,paintAt,health,stationCount,
                                    *logo,logoStation,workspace->names,&control);
       }else if(plainRevision!=sel.revision){
         drawStationName(sel.selected);
         pageRepainted=true;plainRevision=sel.revision;
       }
     }else if(!nowPlaying && (restore || themeChanged || shownRevision!=revision) && request.current()){
       auto* image=logoStation==station ? logo->image() : nullptr;
       if(request.current()){
         if(image)showStationLogo(*image);
         else drawStationName(station);
         pageRepainted=true;
       }
     }
   }
   const char* name=stationCount ? workspace->names[station] : DEFAULT_STATION_NAME;
   const bool redrawNowPlaying=redraw || shownRevision!=revision;
   serviceNowPlaying(request,stationCount ? stationUrls[station] : DEFAULT_URL,
                     name ? name : "",logoStation==station ? logo : nullptr,
                     nowPlaying,redrawNowPlaying);
   if(!wifiVisible && request.current()){
     uint32_t state=volumeNotice.load(std::memory_order_relaxed);
     if(state!=volumeUi::hidden && !volumeUi::timeLeft(state,millis())){
       if(volumeNotice.compare_exchange_strong(state,volumeUi::hidden,std::memory_order_relaxed))
         state=volumeUi::hidden;
     }
     M5Canvas* backdrop=!preview && !nowPlaying && !showingSetup && logoStation==station ? logo->current() : nullptr;
     volumeOverlay.update(showingSetup?volumeUi::hidden:volumeUi::levelOf(state),backdrop,
                          pageRepainted || (nowPlaying && redrawNowPlaying));
   }
   if(!wifiVisible)radioBt::serviceLog();
   if(strip && !ticket && !wifiVisible && !showingSetup && !nowPlaying && request.current()){
     const auto current=control.read();
     const unsigned tick=millis();
     if(current.revision==sel.revision && !current.moving(tick) && !restore &&
        volumeNotice.load()==volumeUi::hidden && logoDone.load()==logoRequest.load()){
       strip->preload(tick,sel,displayHealth(tick),stationCount,*logo,logoStation,
                      station,stationUrls,workspace->singapore,&control,workspace->names);
       strip->reportIfDue(control,sel,millis());
     }
   }
   redraw=false;
   shownRevision=revision;
 }
}
static void resumeStation(){
 if((parked || !netWanted.load()) && !wifiHold.load()){
   parked=false;
   netWanted=playbackOutput.load()==PlaybackOutput::Speaker?speakerPcm.active():btWasConnected;
 }
}
static void changeStation(int delta){
 workspace->trace.action(stationCount<2?"ignored":(delta<0?"station-":"station+"));
 resumeStation();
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
static void browseStation(int direction,uint32_t now){
 auto& control=workspace->carouselUi;
 if(nowPlayingPage.load() || !stationCount){
   // A/C on Now Playing retain their immediate station-switch semantics.
   control.choice.cancel();control.send();control.sdOnly=carousel::none;
   changeStation(direction);
   return;
 }
 if(control.choice.move(requestedStation.load(),stationCount,direction,now)){
   workspace->trace.action(direction<0?"browse-":"browse+");
   control.send();
   if(logoWorker)xTaskNotifyGive(logoWorker);
 }
}
static void commitStation(uint32_t now){
 auto& control=workspace->carouselUi;
 auto& sel=control.choice;
 if(!sel.pending && !sel.visible)return;
 if(setupPage.load() || wifiHold.load() || wifiMenu->visible()){
   sel.cancel();control.send();return;
 }
 if(sel.closing && !sel.moving(now)){
   sel.hide();control.send();
   if(logoWorker)xTaskNotifyGive(logoWorker);
   return;
 }
 const unsigned current=requestedStation.load();
 const auto action=sel.confirm(current,parked || !netWanted.load(),now);
 if(action==carousel::Action::None)return;
 const unsigned start=micros();
 control.send();
 if(action==carousel::Action::Switch){
   control.sdOnly=sel.selected;
   changeStation(int(sel.selected)-int(current));
 }else{
   if(action==carousel::Action::Start)resumeStation();
   if(logoWorker)xTaskNotifyGive(logoWorker);
 }
 control.input.confirm=micros()-start;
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
     if(createManager())wifiMenu->begin();
   }
   return;
 }
 auto& touchTrace=workspace->trace;
 const bool managerVisible=wifiMenu->visible();
 if(radioBt::pairing()){
   const bool touching=M5.Touch.getCount()!=0;
   wifiPrivacy.protect(true,touching,touchTrace);
   workspace->lastInput=0;
   radioBt::pairInput(radioButtons.BtnA.wasClicked(),radioButtons.BtnC.wasClicked(),
                      radioButtons.BtnB.wasClicked(),radioButtons.BtnB.wasHold(),touching);
   return;
 }
 if(wifiPrivacy.protect(managerVisible,M5.Touch.getCount()!=0,touchTrace)){
   workspace->lastInput=0;
   // Never collect password coordinates, including the final release.
   // Already published reports predate this screen.
   if(managerVisible) wifiMenu->input(radioButtons.BtnA.wasClicked(),radioButtons.BtnC.wasClicked(),
                                     radioButtons.BtnB.wasClicked(),radioButtons.BtnB.wasHold());
   return;
 }
 if(!ready)return;
 if(workspace->lastInput){
   const uint32_t gap=now-workspace->lastInput;
   if(gap>workspace->pollMax)workspace->pollMax=gap;
   if(gap>=80)++workspace->pollLate;
   workspace->carouselUi.polled(gap);
 }
 workspace->carouselUi.input=carousel::LoopCost{};
 workspace->lastInput=now;
 touchTrace.sample(now,radioButtons);
 saveVolumeIfIdle(now,radioButtons.BtnA.isPressed() || radioButtons.BtnC.isPressed());
 saveThemeIfIdle(now,radioButtons.BtnB.isPressed());
 if(radioBt::visible()){
   const bool back=radioButtons.BtnB.wasHold();
   const bool a=radioButtons.BtnA.wasClicked(),c=radioButtons.BtnC.wasClicked(),b=radioButtons.BtnB.wasClicked();
   if(back || a || c || b){
     touchTrace.action("btMenu");
     radioBt::input(a,c,b,back);
     refreshSetup();
   }
   return;
 }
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
     while(!logoWorker && (choice==SetupItem::Bluetooth || (setupUi::info(choice) && choice!=SetupItem::Network)))
       choice=setupUi::step(choice,back,false);
     setupChoice.store(choice);
     setupStatus.store(SetupStatus::None);
     refreshSetup();
   }else if(radioButtons.BtnB.wasClicked()){
     const auto selected=setupChoice.load();
     if(selected==SetupItem::Version)return;
     if(selected==SetupItem::Network && !setupDetails.load()){
       touchTrace.action("wifi");
       wifiMenu->enter();
       return;
     }
     if(selected==SetupItem::WireGuard){
       touchTrace.action("wireguard");
       wg02::toggle();
       if(ready && wg02::shouldRevoke(workspace->singapore[requestedStation.load()],wg02::isLan(),wg02::enabled())){
         stationPcmPaused=true;
         pausePcm();
         if(speakerPcm.active() && !speakerPcm.flush())Serial.println("[SPEAKER] WG flush restart failed");
         ++wgCut; // HTTP owner fences the final producer position for the decoder.
       }
       setupStatus.store(SetupStatus::None);
       refreshSetup();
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
     if(selected==SetupItem::Bluetooth){
       touchTrace.action("btOpen");
       if(!radioBt::open())setupStatus.store(SetupStatus::StartFailed);
     }else if(selected==SetupItem::Speaker){
       touchTrace.action("speaker");
       radioBt::disable();
     }
     refreshSetup();
   }
   return;
 }
 if(radioButtons.BtnA.wasClicked())browseStation(-1,now);
 else if(radioButtons.BtnC.wasClicked())browseStation(1,now);
 else if(radioButtons.BtnB.wasClicked() && logoWorker){
   touchTrace.action(nowPlayingPage.load()?"radio":"nowPlaying");
   workspace->carouselUi.choice.hide();
   workspace->carouselUi.send();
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
 result.enabled=radioBt::enabled();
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
static std::atomic<uint32_t> nh{0},netBytes{0},netRecoveries{0},boundaryAt{0},stackFree{0};
static std::atomic<bool> netOnline{false},boundary{false},stationBoundary{false};
static uint32_t netFill(){return nh.load(std::memory_order_acquire)-nt.load(std::memory_order_acquire);}

// Best-effort UI traffic observes playback signals without owning audio state.
static std::atomic<unsigned> uiPcmFill{0};
static std::atomic<uint32_t> uiSampleAt{0},uiStableSince{0};

static carousel::Health displayHealth(uint32_t now){
 auto& ui=workspace->carouselUi;
 const unsigned since=ui.stableAt.load();
 const bool busy=wifiHold.load() || wifiLost.load() || radioHealth::paging.load() ||
                 radioHealth::negotiating.load() || boundary.load();
 return {netFill(),ui.pcm.load(),since && now-since>=1250 && now-ui.sampleAt.load()<=250,
         !netWanted.load(),busy};
}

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
static radioHealth::Refill refill;
static radioHealth::Renewal renewal;
static wg02::RadioSocket* wgStream=nullptr;
static_assert(wg02::remoteTarget<=NET_CAP,"remote prefill must fit");
static std::atomic<unsigned> streamTarget{RECOVERY_PREFILL},openedAt{0};
struct RadioRxStats {
 std::atomic<unsigned> gap{0}, poll{0}, readUs{0}, ring{0}, fence{0};
 std::atomic<unsigned> phase{0}, idle{0}, left{0}, raw{0}, cause{0};
 std::atomic<unsigned> refresh{0};
 std::atomic<unsigned> polls{0},empty{0},peakOffer{0},maxIdle{0},late{0},session{0};
 bool offered=false;
 uint32_t previous=0; // time after the previous receive call, HTTP task only

 static void peak(std::atomic<unsigned>& field,unsigned value){
   unsigned old=field.load(std::memory_order_relaxed);
   while(value>old && !field.compare_exchange_weak(old,value,std::memory_order_relaxed)){}
 }
 static const char* name(unsigned p){
   static const char* const names[]={"plain","size","data","crlf","trailers","end","bad","full","boundary","off","paging"};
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
   report.printf("[FLOW] session=%u polls=%u empty=%u offer_max=%u idle_max_ms=%u late_ms=%u holds=%u holding=%u pause_ms=%u\n",
     session.load(),polls.exchange(0),empty.exchange(0),peakOffer.exchange(0),maxIdle.exchange(0),late.exchange(0),
     refill.entries,unsigned(refill.holding),refill.holding?unsigned(millis()-refill.began):refill.lastPause);
   unsigned c=cause.exchange(0);
   if(c)report.printf("[HTTP CAUSE] state=%s raw=%u tcp=%u wifi=%u refill_timeout=%u\n",
     name(c&15u),(c>>8)&65535u,(c>>4)&1u,(c>>5)&1u,(c>>6)&1u);
 }
};
static RadioRxStats radioRx;

// Count progress on framing as transport activity, never as AAC. Return
// only HTTP body bytes to the existing positioned metadata stripper.
static __attribute__((noinline)) size_t pollRadio(uint8_t* buf,size_t capacity,uint32_t& last,bool remote){
 const uint32_t now=millis();
 if(radioRx.previous)RadioRxStats::peak(radioRx.gap,now-radioRx.previous);
 const uint32_t before=radioChunks.framingBytes();
 const uint32_t start=micros();
 if(remote)wgStream->advance(now,radioChunks);
 const int avail=remote?wgStream->offered(radioChunks):urlPtr->available();
 radioRx.offered=avail>0;
 ++radioRx.polls;
 if(avail>0)RadioRxStats::peak(radioRx.peakOffer,unsigned(avail));
 else ++radioRx.empty;
 const uint32_t polled=micros();
 const size_t count=avail>0?min((size_t)avail,capacity):0;
 const size_t wire=count?(remote?size_t(wgStream->payload(radioChunks,buf,count)):urlPtr->readBytes(buf,count)):0;
 const uint32_t finished=micros();
 radioRx.previous=millis();
 if(wire || radioChunks.framingBytes()!=before)last=radioRx.previous;
 RadioRxStats::peak(radioRx.poll,polled-start);
 RadioRxStats::peak(radioRx.readUs,finished-polled);
 radioRx.phase.store(unsigned(radioChunks.phase()));
 radioRx.left.store(radioChunks.remaining());
 radioRx.raw.store(radioChunks.phase()==RadioChunks::Phase::Plain?
   (avail>int(wire)?unsigned(avail)-unsigned(wire):0u):radioChunks.pending());
 radioRx.idle.store(radioRx.previous-last);
 RadioRxStats::peak(radioRx.maxIdle,radioRx.previous-last);
 return wire;
}

static void networkTask(void*){
 // One exclusive PSRAM scratch area for HTTP, leaving stack for DNS and redirects.
 auto& chunk=*reinterpret_cast<uint8_t (*)[1024]>(netData+NET_CAP);
 bool opened=false,deadPending=false,remote=false,opening=false;
 bool directIcy=false,legacy=false;
 uint32_t last=0,deadSince=0,started=0,attempts=0,stackAt=0;
 unsigned pausedAt=0,currentStation=requestedStation.load(),preparedStation=MAX_STATIONS;
 wg02::HttpRetry retry;
 auto& vpn=*wgStream;
 auto& stationNames=workspace->names;
 auto& delivery=workspace->delivery;
 bool selected=false;
 auto finish=[&](){
   delivery.cancel();
   radioHealth::stopQuiet(radioHealth::quiet.load());
   netOnline=false;streamStation.store(MAX_STATIONS);
   if(remote)vpn.release();
   else if(opening || opened){urlPtr->end();httpClientPtr->stop();}
   opened=opening=remote=deadPending=false;
   radioRx.pause(9);
 };
 auto stale=[&](){
   return wifiHold.load() || !netWanted.load() || requestedStation.load()!=currentStation ||
          wgCut.load()!=wgCutAck.load() || (remote && !wg02::streamCurrent(vpn.generation));
 };
 for(;;){
   uint32_t now=millis();
   const unsigned ticket=wifiHold.load();
   const unsigned cut=wgCut.load();
   if(cut!=wgCutAck.load()){
     finish();retry.reset();
     if(boundary.load()){delay(5);continue;}
     boundaryAt=nh.load();stationBoundary=true;boundary.store(true,std::memory_order_release);
     wgCutAck.store(cut);
     continue;
   }
   if(ticket || !netWanted.load()){
     if(opened || opening){
       finish();retry.reset();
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
   if(currentStation!=nextStation){
     finish();retry.reset();
     if(boundary.load()){delay(5);continue;}
     currentStation=nextStation;selected=true;
     boundaryAt=nh.load();stationBoundary=true;boundary.store(true,std::memory_order_release);
     Serial.printf("[STATION] network accepted=%u/%u\n",currentStation+1,stationCount);
   }
   if(remote && !wg02::streamCurrent(vpn.generation)){
     bool hadAudio=opened;
     finish();retry.reset();
     if(hadAudio && !boundary.load()){boundaryAt=nh.load();boundary=true;}
     if(hadAudio && wg02::enabled())++netRecoveries;
     continue;
   }
   if(!opened && !opening){
     if(!retry.dueNow(now)){delay(10);continue;}
     if(WiFi.status()!=WL_CONNECTED){
       wifiLost=true;
       delay(200);continue;
     }
     const bool internet=workspace->singapore[currentStation];
     if(!wg02::selectStream(internet)){delay(25);continue;}
     const bool viaTunnel=!internet && !wg02::isLan();
     // Don't tie up the VPN receive slots while the previous session drains.
     if(viaTunnel && boundary.load()){delay(5);continue;}
     if(preparedStation!=currentStation){
       if(boundary.load()){delay(5);continue;}
       if(logoWorker){
         logoDone.store(MAX_STATIONS);
         logoRequest.store(currentStation);
         xTaskNotifyGive(logoWorker);
         // Do not open audio until the logo worker has released its socket and buffers.
         while(logoDone.load(std::memory_order_acquire)!=currentStation && !wifiHold.load() && wgCut.load()==wgCutAck.load())delay(10);
         if(wifiHold.load() || wgCut.load()!=wgCutAck.load())continue;
       }
       preparedStation=currentStation;
       if(requestedStation.load()!=currentStation || !netWanted.load())continue;
     }
     if(stale())continue;
     started=millis();++attempts;
     const char* stream=stationCount?stationUrls[currentStation]:DEFAULT_URL;
     if(workspace->singapore[currentStation])stream=wg02::direct(stationNames[currentStation]);
     radioChunks.reset(false);
     radioRx.pause(9);
     opening=true;remote=viaTunnel;
     directIcy=internet && singaporeMetadata;
     if(remote)vpn.begin(stream,wg02::connectedGeneration(),started);
     else {
       urlPtr->httpRequest().addRequestHeader("Icy-MetaData",directIcy?"1":"0");
       opened=stream && urlPtr->begin(stream,"*/*");
       if(opened && directIcy){
         const char* intervalHeader=urlPtr->httpRequest().getReplyHeader("icy-metaint");
         uint32_t interval=0;
         if(intervalHeader && !SingaporeMetadata::parseInterval(intervalHeader,interval))opened=false;
         legacy=!interval;
         singaporeMetadata->open(interval,attempts,true);
       }
     }
   }
   if(opening){
     if(stale()){finish();continue;}
     if(remote){
       vpn.advance(millis(),radioChunks);
       if(vpn.step!=wg02::Stream::Failed && vpn.step!=wg02::Stream::Audio){delay(2);continue;}
       opened=vpn.step==wg02::Stream::Audio;
       Serial.printf("[WG HTTP] gen=%u peer=192.168.8.8:8088 result=%s errno=%d sent=%u status=%u first_ms=%u headers=%u fd=%u/%u\n",
                     vpn.generation,vpn.reason,vpn.error,vpn.sent,vpn.status,vpn.firstMs,vpn.used,vpn.opens,vpn.closes);
     }
     if(stale()){finish();continue;}
     stackFree=uxTaskGetStackHighWaterMark(nullptr);
     Serial.printf("[NET] attempt=%u station=%u duration_ms=%u result=%d stack_free=%u\n",
                   unsigned(attempts),currentStation+1,unsigned(millis()-started),opened,unsigned(stackFree.load()));
     if(!opened){
       const bool failedRemote=remote;
       finish();
       if(failedRemote)retry.failed(millis());
       else {retry.start=millis();retry.wait=3000;}
       continue;
     }
     opening=false;
     if(radioBt::LanTrial::eligible(remote,workspace->singapore[currentStation],selected) &&
        lanTrial.exchange(false))streamTarget.store(wg02::remoteTarget);
     else streamTarget.store(wg02::prefill(remote,RECOVERY_PREFILL));
     selected=false;
     radioRx.session=attempts;
     openedAt.store(millis());
     streamStation.store(currentStation);
     netOnline=true;last=millis();deadPending=false;
     continue;
   }
   // Wait for decoder reset before publishing bytes of the next session.
   // Opening the connection itself overlaps draining the old session.
   uint32_t h=nh.load(std::memory_order_relaxed),free=NET_CAP-(h-nt.load(std::memory_order_acquire));
   const bool waiting=boundary.load();
   if(waiting || free<sizeof(chunk)){
     delivery.cancel();
     radioHealth::stopQuiet(radioHealth::quiet.load());
     if(waiting)++radioRx.fence;else ++radioRx.ring;
     radioRx.pause(waiting?8:7);
     last=now;deadPending=false;delay(5);continue;
   }
   // Apply TCP backpressure only to this audio session. Keep the tunnel
   // pump, TCP stack, Wi-Fi association and ordinary recovery timers live.
   if(radioHealth::quiet.load()){
     const unsigned grant=radioHealth::quiet.load();
     const unsigned since=radioHealth::pageStart.load();
     if(!deadPending && !wifiHold.load() && !wifiLost.load() && netWanted.load() &&
        requestedStation.load()==currentStation && radioHealth::pageSession.load()==attempts &&
        radioHealth::pageRevision.load()==stationRevision.load() &&
        radioBt::PageWindow::safe(NET_CAP-free) && WiFi.status()==WL_CONNECTED &&
        radioBt::PageReserve::hold(millis()-since,radioHealth::pageBudget.load(),
                                   NET_CAP-free,radioHealth::pageFloor.load()) &&
        radioHealth::acknowledge(grant,h)){
       delivery.hold(grant,stationRevision.load());
       const unsigned t=millis();
       const unsigned baseline=radioHealth::rxBytes.load();
       delay(5);
       radioHealth::pausedBytes.fetch_add(radioHealth::rxBytes.load()-baseline);
       const unsigned held=millis()-t;
       last+=held;
       radioHealth::pauseMs.fetch_add(held);
       radioRx.pause(10);
       continue;
     }
     radioHealth::stopQuiet(grant);
   }
   if(delivery.ticket)
     delivery.resume(radioHealth::snapshotGate(),millis(),attempts,stationRevision.load(),remote);
   const size_t wire=pollRadio(chunk,sizeof(chunk),last,remote);
   const size_t n=directIcy?singaporeMetadata->strip(chunk,wire,h):wire;
   now=millis();
   if(wire){last=now;deadPending=false;}
   if(stale())continue;
   const unsigned beforePublish=delivery.measuring?h-nt.load():0;
   if(n){
     retry.reset();
     uint32_t pos=h&(NET_CAP-1),first=min((uint32_t)n,NET_CAP-pos);
     memcpy(netData+pos,chunk,first);memcpy(netData,chunk+first,n-first);

     if(directIcy)singaporeLegacy.store(legacy,std::memory_order_relaxed);
     nh.store(h+n,std::memory_order_release);netBytes.fetch_add(n);
   }
   // Read cached staging counters only. Count AAC after ICY stripping.
   if(delivery.measuring)
     delivery.observe(millis(),attempts,stationRevision.load(),beforePublish,n,radioRx.raw.load()+wire);
   // A valid final chunk or broken framing ends this response even on a
   // persistent socket. Use the same 500 ms dead-response grace period.
   bool dead=radioChunks.terminal() || (remote?vpn.step==wg02::Stream::Failed:
                (!wire && !httpClientPtr->connected() && !radioRx.offered));
   if(dead){if(!deadPending){deadPending=true;deadSince=now;}}
   else deadPending=false;
   // One stale-session-proof request, consumed by the sole socket owner.
   const unsigned requested=radioRx.refresh.load();
   const bool exhausted=requested && radioRx.refresh.exchange(0)==attempts &&
       !boundary.load() && !deadPending && now-last<5000 && netFill()<streamTarget.load();
   if((deadPending && now-deadSince>=500)||now-last>=5000||WiFi.status()!=WL_CONNECTED||exhausted){
     const int pending=remote?vpn.available():httpClientPtr->available();
     const bool connected=remote?vpn.step==wg02::Stream::Audio:httpClientPtr->connected();
     radioHealth::mark(radioHealth::Recover);
     radioRx.cause.store(0x80000000u | unsigned(radioChunks.phase()) |
       (connected?16u:0u) | (WiFi.status()==WL_CONNECTED?32u:0u) | (exhausted?64u:0u) |
       ((pending>0?unsigned(pending):0u)&65535u)<<8);
     radioRx.pause(9);
     Serial.printf("[NET RECOVERY] dead=%d idle=%u fill=%u\n",dead,(unsigned)(now-last),(unsigned)netFill());
     if(remote){
       Serial.printf("[WG HTTP] end=%s errno=%d phase=%u remaining=%u gen=%u\n",
         radioChunks.terminal()?(radioChunks.phase()==RadioChunks::Phase::Done?"final-chunk":"bad-chunk"):
         exhausted?"refill-timeout":connected?"idle-or-wifi":vpn.reason,vpn.error,unsigned(radioChunks.phase()),radioChunks.remaining(),vpn.generation);
       retry.failed(now);
     }
     finish();netRecoveries.fetch_add(1);
     boundaryAt=nh.load();boundary=true;
   }
   if(now-stackAt>=2000){stackAt=now;stackFree=uxTaskGetStackHighWaterMark(nullptr);}
   const uint32_t wait=wire?1:5;
   const uint32_t sleepAt=millis();
   delay(wait);
   const uint32_t slept=millis()-sleepAt;
   if(slept>wait)RadioRxStats::peak(radioRx.late,slept-wait);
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

#include "BtManager.h"

static void resetReaderClock(){
 audio_tools::awc_pacing.interrupt();
 // Lease has drained. Keep interval totals but break the callback gap chain.
 portENTER_CRITICAL(&audio_tools::awc_pcm_mux);
 audio_tools::awc_pcm.last_call=0;
 portEXIT_CRITICAL(&audio_tools::awc_pcm_mux);
}
static void pausePcm(){
 audio_tools::awc_pcm_pause();
 resetReaderClock();
 audio_tools::awc_pcm_discard_ring();
 if(bluetoothStarted)a2dpPtr->clear();
 else audio_tools::a2dp_buffer.clear(); // TX config is private to the startup worker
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
 if(next==PlaybackOutput::Bluetooth && !bluetoothStarted)return false;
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
   speakerPcm.end();
   a2dpPtr->setVolume(volumePercent/100.0f);
 }
 playbackOutput.store(next);
 btWasConnected=next==PlaybackOutput::Bluetooth;
 uiStableSince=0;
 netWanted=!wifiHold.load() && !parked;
 if(radioBt::rt && bluetoothStarted)
   radioBt::rt->record(btWasConnected?"bt-output":"speaker-output");
 resumePcm();
 Serial.printf("[OUTPUT] %s\n",outputName(next));
 return true;
}

namespace radioWifi {
void wakeDisplay(){
 if(logoWorker)xTaskNotifyGive(logoWorker);
 else if(wifiMenu->panel.visible.load())wifiMenu->panel.draw();
 else if(ready && setupPage.load())drawFallbackSetup();
}
void suspendRadio(){
 radioHealth::mark(radioHealth::Wifi);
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
 radioHealth::mark(radioHealth::Wifi);
 // stationPcmPaused stays true until normal .54 prefill and output readiness.
 ++stationRevision;
 ++displayRevision;
 if(!play)wg02::releaseRoute();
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
 Serial.printf("AudioTools AAC %s - WireGuard radio / A2DP + Internal Speaker\n",setupUi::firmwareVersion);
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
 savedOutput=PlaybackOutput::Speaker; // Start here until the selected receiver enters STARTED.
 volumePercent=volumeUi::restoredLevel(p.getUChar(volumeKey,volumeUi::maxLevel));
 volumePreference.saved=volumePercent;
 themePreference.restore(p.getUChar(themeKey,0));
 lightRequested.store(themePreference.selected);
 displayTheme::apply(themePreference.selected);
#if AWC_UDP_ARTWORK
 artworkEnabled.store(p.getBool("albumArtwork",false));
#endif
 p.end();
 radioBt::init();
 wg02::begin();
 if(!createManager()){
   M5.Display.fillScreen(displayTheme::colors().bg);
   M5.Display.setTextColor(displayTheme::colors().fg,displayTheme::colors().bg);
   M5.Display.drawString("Low memory. B to retry Wi-Fi",8,90,&setupFont(false));
   return;
 }
 Serial.printf("[WIFI MEM] PSRAM state=%u\n",unsigned(sizeof(*wifiMenu)));
 wifiMenu->begin();
}

bool radioWifi::bootRadio(Bootstrap& boot,JsonArray stations){
 const bool retry=boot.state==Startup::Failed;
 const bool ok=boot.run([&](Bootstrap::Stage stage)->bool{
   if(stage==Bootstrap::Catalogue){
     loadStationCatalog(stations);
     return stationCount!=0;
   }
   if(stage==Bootstrap::Bind){
     mem("WiFi connected (modem sleep enabled)");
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
     // Task-only HTTP object. Wi-Fi driver, Client and DMA storage stay put.
     if(!radioHealth::ensureStream(urlPtr,httpClient,radioWifi::external)){
       Serial.println("[HTTP] URLStream PSRAM unavailable");return false;
     }
     auto& url=*urlPtr;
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
     aacPtr=&aac;
     decoderPtr=&decoder;
     a2dpPtr=&a2dp;
     return true;
   }
   if(stage==Bootstrap::Buffers){
     if(!singaporeMetadata){
       for(unsigned i=0;i<stationCount;++i)if(workspace->singapore[i]){
         void* memory=radioWifi::external(sizeof(SingaporeMetadata));
         if(memory)singaporeMetadata=new(memory) SingaporeMetadata;
         Serial.printf("[ICY] psram=%u\n",singaporeMetadata?unsigned(sizeof(SingaporeMetadata)):0u);
         break;
       }
     }
     if(!wgStream){
       void* storage=radioWifi::external(sizeof(wg02::RadioSocket));
       if(!storage){Serial.println("[WG HTTP] PSRAM allocation failed");return false;}
       wgStream=new(storage) wg02::RadioSocket{};
     }
     if(!netData)netData=(uint8_t*)heap_caps_malloc(NET_CAP+1024,MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT);
     if(!netData || !esp_ptr_external_ram(netData) || !esp_ptr_external_ram(netData+NET_CAP+1024-1)){
       heap_caps_free(netData);
       netData=nullptr;
       Serial.println("[NET] PSRAM allocation failed");
       return false;
     }
     Serial.printf("[NET] PSRAM verified: %u bytes; PSRAM free=%u bytes\n",
                   (unsigned)NET_CAP,(unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
     if(!audio_tools::awc_pcm_init()){
       Serial.println("[PCM] PSRAM allocation failed");
       return false;
     }
     Serial.printf("[PCM] Shared PSRAM ring capacity=%u bytes\n",(unsigned)a2dpPtr->buffer().size());
     return true;
   }
   if(stage==Bootstrap::Output){
     if(!switchOutput(savedOutput))return false;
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
   if(xTaskCreatePinnedToCore(networkTask,"awc-http",4096,nullptr,1,nullptr,0)!=pdPASS){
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
     if(radioBt::rt)radioBt::rt->telemetry.begin(logoWorker);
     constexpr size_t capacity=4096;
     auto storage=static_cast<char*>(heap_caps_malloc(capacity,MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT));
     if(storage)report.attach(storage,capacity);
     else Serial.println("[STAT] PSRAM unavailable, periodic reports disabled");
   }
   netWanted.store(startupWantsNetwork,std::memory_order_release);
   ready=true;
   return true;
 });
 // A failed bootstrap has no HTTP/display worker to close the UDP socket.
 if(!ok && boot.next>Bootstrap::Bind)suspendNowPlayingNetwork();
 return ok;
}
void loop(){
 serviceVolume();
 if(!ready){
   if(wifiMenu)wifiMenu->tick(false);
   delay(10);
   return;
 }
 commitStation(millis());
 if(wifiLost.load() && !wifiHold.load()){
   if(WiFi.status()==WL_CONNECTED)wifiLost=false;
   else {
      if(radioBt::rt && radioBt::enabled())++radioBt::rt->wifiInterruptions;
      wifiMenu->recover();
    }
 }
 if(workspace)workspace->trace.finishPoll();
 const auto link=sampleMedia();
 const bool started=mediaStarted(link,link.connectionGeneration);
 const bool useReceiver=radioBt::service(millis(),!wifiHold.load() && !wifiMenu->visible() && !wifiLost.load(),link.connected,started);
 if(radioBt::rt)btLosses=radioBt::rt->policy.losses;
 // Only the decoder loop can revoke the PCM lease. Keep the HTTP producer,
 // positioned AAC session and current station alive over output changes.
 const auto desired=useReceiver?PlaybackOutput::Bluetooth:PlaybackOutput::Speaker;
 static uint32_t retrySpeaker=0;
 if(desired!=playbackOutput.load() && (!retrySpeaker || int32_t(millis()-retrySpeaker)>=0)){
   if(!switchOutput(desired)){
     retrySpeaker=millis()+2000;
     setupStatus.store(SetupStatus::StartFailed);
   }else retrySpeaker=0;
 }
 const bool usingBluetooth=playbackOutput.load()==PlaybackOutput::Bluetooth;
 const bool btConnected=bluetoothStarted && link.connected;
 const bool outputReady=usingBluetooth?btConnected && useReceiver:speakerPcm.active();
 // Keep speaker playback and HTTP active while the receiver negotiates media.
 const bool decodeReady=outputReady && (!usingBluetooth || mediaStarted(link,link.connectionGeneration));
 const bool hasBoundary=boundary.load(std::memory_order_acquire);
 const bool discardEndedSession=stationPcmPaused || stationBoundary.load() || !decodeReady;
 if(hasBoundary && (discardEndedSession || nt.load()==boundaryAt.load())){
   // The producer holds the new session behind boundary until reset succeeds.
   if(discardEndedSession)nt.store(boundaryAt.load(),std::memory_order_release);
   const unsigned resetAt=micros(),priorWrite=pcmWriteUs;
   const bool resetOk=resetCodec();
   workspace->carouselUi.input.reset=micros()-resetAt;
   workspace->carouselUi.input.resetOut=pcmWriteUs-priorWrite;
   if(resetOk){
     if(singaporeMetadata)singaporeMetadata->resetSession();
     aacSessionStart=nt.load(std::memory_order_relaxed);
     stationBoundary=false;
     recoveryPrefill=true;
     Serial.println("[BUFFER] Waiting for next session prefill");
     boundary.store(false,std::memory_order_release);
   }
 }
 // Drain an old session even if it ended before reaching the prefill target.
 if(recoveryPrefill && !boundary.load() && netOnline.load() && netFill()>=streamTarget.load()){
   recoveryPrefill=false;
   Serial.printf("[BUFFER] Ready: %u bytes target=%u prefill_ms=%u\n",(unsigned)netFill(),streamTarget.load(),unsigned(millis()-openedAt.load()));
 }
 if(!wifiHold.load() && !parked && stationPcmPaused && outputReady && !boundary.load() && !recoveryPrefill &&
    wgCut.load()==wgCutAck.load() && netOnline.load() && streamStation.load()==requestedStation.load()){
   stationPcmPaused=false;
   resumePcm();
 }
 auto& pacing=audio_tools::awc_pacing;
 bool timedBt=false;
 // Only a sustained, measured empty Bluetooth stream can enter a hold.
 // Preserve Helix, cursor and HTTP ownership. The normal no-reader path
 // supplies silence. Never discard buffered PCM or hold a session fence.
 const unsigned session=radioRx.session.load();
 const bool wasHolding=refill.holding;
 const bool eligible=usingBluetooth && decodeReady && codecStarted && !stationPcmPaused &&
     !wifiHold.load() && !parked && netOnline.load() && !boundary.load() && !recoveryPrefill &&
     requestedStation.load()==streamStation.load() && netWanted.load();
 const unsigned reserve=netFill();
 const bool holding=refill.step(millis(),eligible,reserve,
     eligible && reserve<4096?a2dpPtr->buffer().available():0,streamTarget.load());
 if(renewal.step(millis(),eligible,refill,reserve))radioRx.refresh.store(session);
 if(holding && !wasHolding){
   audio_tools::awc_pcm_pause();
   resetReaderClock();
   uiStableSince=0;
   radioHealth::mark(radioHealth::Recover);
 }else if(wasHolding && !holding){
   radioRx.refresh.store(0);
   if(usingBluetooth)resumePcm();
 }
 if(!holding && !stationPcmPaused && decodeReady && codecStarted && (!recoveryPrefill || boundary.load())){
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
     decodeSingapore=singaporeMetadata && workspace->singapore[requestedStation.load()];
     decodeAccepted+=decoderPtr->write(chunk,n);
     uint32_t cost=micros()-decodeStart;
     workspace->carouselUi.input.decode+=cost;
     workspace->carouselUi.input.output+=pcmWriteUs;
     if(timedBt)pacing.decoded(cost,pcmWriteUs);
     pcmOutputUs+=pcmWriteUs;
     decodeUs+=cost; ++decodeCalls; if(cost>decodeMaxUs)decodeMaxUs=cost;
     nt.store(t+n,std::memory_order_release);bytesCopied+=n;
     uint32_t elapsed=millis()-start;
     if(elapsed>maxCopyMs)maxCopyMs=elapsed;
     if(elapsed>=200 && usingBluetooth && mediaStarted(readMedia(),link.connectionGeneration))++microStalls;
   }
 }
 if(usingBluetooth && (holding || !timedBt || !netFill() || boundary.load()))pacing.interrupt();
 streamActive=netOnline.load();recoveries=netRecoveries.load();
 const auto mediaNow=sampleMedia();
 const bool playing=outputReady && (!usingBluetooth || mediaStarted(mediaNow,link.connectionGeneration))
                    && streamActive && !stationPcmPaused && !boundary.load() && !recoveryPrefill;
 if(singaporeMetadata && decodeReady && workspace->singapore[requestedStation.load()])
   singaporeMetadata->advance(audio_tools::awc_pcm_played.load(std::memory_order_acquire));
 saveLastStation(playing);
 uint32_t now=millis();
 sampleDisplayAudio(playing && !holding,now);
 // Keep the existing Now Playing gates independent. Sample shared PCM only
 // while the main display can actually render or warm the SD thumbnails.
 auto& carouselUi=workspace->carouselUi;
 carouselUi.stationPaused.store(stationPcmPaused,std::memory_order_relaxed);
 if(!playing || holding || nowPlayingPage.load() || setupPage.load())carouselUi.stableAt=0;
 else if(now-carouselUi.sampleAt.load()>=80){
   carouselUi.pcm=a2dpPtr->buffer().available();
   carouselUi.sampleAt=now;
   if(!carouselUi.stableAt.load())carouselUi.stableAt=now;
 }
 if(radioBt::rt){
   auto& journal=radioBt::rt->log;
   if(journal.dirty || radioBt::rt->menu.page==radioBt::Menu::Diagnostics){
     if(!playing || holding)journal.audioGood=0;
     else if(now-journal.sampled>=80){
       journal.sampled=now;
       journal.audioGood=a2dpPtr->buffer().available()>=3072?now:0u;
     }
   }
   auto& meter=radioBt::rt->telemetry;
   meter.tasks(bluetoothStarted,!usingBluetooth);
   meter.watch(now,((wifiHold.load() || wifiLost.load())?unsigned(radioHealth::Wifi):0u) |
     ((boundary.load() || holding || recoveryPrefill)?unsigned(radioHealth::Recover):0u) |
     (radioHealth::negotiating.load()?unsigned(radioHealth::Bluetooth):0u));
 }
 wifiMenu->tick(playing);
 report.collect();
 if(now-lastLogMs>=5000 && report.idle()){
   // Freeze the interval before formatting. The consumer never reads
   // live interval counters while emitting this snapshot.
   auto pcm=audio_tools::awc_pcm_snapshot();
   if(radioBt::rt)radioBt::rt->reportedBt+=pcm.underruns;
   const uint32_t reportStart=micros();
   const unsigned reportFill=a2dpPtr->buffer().available();
   if(usingBluetooth)pacing.beginLog();
   report.printf("[STAT] %u B/s RSSI=%d active=%d bt=%d media=%s recoveries=%u uptime=%u\n",(unsigned)((uint64_t)bytesCopied*1000/(now-lastLogMs)),WiFi.RSSI(),streamActive,btConnected,mediaName(mediaNow.state),(unsigned)recoveries,(unsigned)now);
   report.printf("[NET] rx=%u B/s fill=%u/%u boundary=%d stack_free=%u\n",(unsigned)((uint64_t)netBytes.exchange(0)*1000/(now-lastLogMs)),(unsigned)netFill(),(unsigned)NET_CAP,(int)boundary.load(),(unsigned)stackFree.load());
   radioRx.log();
   if(usingBluetooth){
     report.printf("[BT STAT] losses=%u max_copy_ms=%u slow_copies=%u pace=%u/%u/%u/%u/%u/%u\n",
       (unsigned)btLosses,(unsigned)maxCopyMs,(unsigned)microStalls,
       (unsigned)pacing.gapMs,(unsigned)pacing.writeUs,(unsigned)pacing.nonOutputUs,
       (unsigned)pacing.logMs,(unsigned)pcm.shortages.ageMs,(unsigned)pcm.shortages.duringLog);
   }else{
     report.printf("[BT STAT] losses=%u max_copy_ms=%u slow_copies=%u\n",(unsigned)btLosses,(unsigned)maxCopyMs,(unsigned)microStalls);
   }
   if(usingBluetooth && (pcm.underruns || pcm.short_writes))uiStableSince=0;
   report.printf("[PCM] underrun_source=A2DP fill=%u/%u min=%d calls=%u underruns=%u missing_bytes=%u max_gap_ms=%u max_read_ms=%u short_writes=%u dropped_bytes=%u\n",reportFill,(unsigned)a2dpPtr->buffer().size(),pcm.calls?(int)pcm.min_fill:-1,(unsigned)pcm.calls,(unsigned)pcm.underruns,(unsigned)pcm.missing,(unsigned)pcm.max_gap,(unsigned)pcm.max_read,(unsigned)pcm.short_writes,(unsigned)pcm.dropped);
   if(!usingBluetooth){
     const auto speaker=speakerPcm.snapshot();
     if(radioBt::rt)radioBt::rt->reportedSpeaker+=speaker.underruns;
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
   const auto wg=wg02::stats();
   const auto usage=displayResources();
   constexpr unsigned psCaps=MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT;
   report.printf("[UI MEM] udp=%u view=%u frame=%u art=%u cache_in_art=%u alloc_free=%u/%u peak_ps=%u stack=%u fail=%u defer=%u art_aac_min=%d\n",
     usage.feed,usage.view,usage.frame,usage.art,usage.cache,usage.allocations,usage.releases,
     unsigned(heap_caps_get_total_size(psCaps)-heap_caps_get_minimum_free_size(psCaps)),usage.stack,
     usage.failed,usage.deferred,usage.minAac==~0u?-1:int(usage.minAac));
   report.printf("[WG] route=%s status=%s handshakes=%u tx=%u rx=%u drops=%u invalid=%u replay=%u stack=%u log_lost=%u\n",
                 wg.route,wg02::label(wg02::status()),wg.handshakes,wg.tx,wg.rx,wg.drops,
                 wg.invalid,wg.replayed,wg.stack,wg.logDrops);
   report.printf("[WG Q] rejected=%u fin=%u policy=%u stale=%u tx_full=%u rx_full=%u input_fail=%u send_fail=%u rx_busy=%u peak_rx_tx=%u/%u pump_gap_ms=%u udp_open_close=%u/%u udp_throttle=%u\n",
                 wg.rejected,wg.rejectedFin,wg.refused,wg.stale,wg.txFull,wg.rxFull,wg.inputFail,wg.sendFail,
                 wg.rxBusy,wg.rxPeak,wg.txPeak,wg.pumpGap,wg.opened,wg.closed,wg.udpPressure);
   if(usingBluetooth && playing)logBluetoothStacks(now,mediaNow);
   if(workspace->pollLate || workspace->trace.lostReports() || lanTrial.load())
     report.printf("[INPUT] poll_max_ms=%u gaps80=%u trace_drop=%u lan100_armed=%u\n",
       unsigned(workspace->pollMax),unsigned(workspace->pollLate),
       workspace->trace.lostReports(),unsigned(lanTrial.load()));
   workspace->pollMax=workspace->pollLate=0;
   reportArtworkProgress(report);
   radioBt::diagnostics(report);
   if(radioBt::rt)radioBt::rt->telemetry.log(report);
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
 }else{
   if(!radioBt::event(report))workspace->trace.publish(report);
   if(carouselUi.ready.load())carouselUi.log(report);
 }
 report.grant();
 delay(outputReady?1:20);
}
