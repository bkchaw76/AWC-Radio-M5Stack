// M5Stack Core2: HTTP MP3 -> PSRAM rings -> Bluetooth A2DP or internal speaker
// NOT COMPILED OR TESTED. Verify API names against your installed versions of
// ESP32-A2DP, arduino-audio-tools and M5Unified (marked "VERIFY" below).
//
// Data flow (each stage is its own task, joined by lock-free PSRAM rings):
//   netTask (HTTP, reconnect) -> g_mp3 ring -> decTask (Helix MP3)
//   -> g_pcm ring -> { A2DP callback (BT task) | spkTask (M5.Speaker) }
//   -> spectrum snapshot queue -> loop() (GUI)
//
// Stream must be 44.1 kHz stereo MP3 (CBR 128k recommended), plain HTTP.

#include <Arduino.h>
#include <WiFi.h>
#include <HTTPClient.h>
#include <Preferences.h>
#include <ArduinoJson.h>
#include <atomic>
#include <algorithm>
#include "esp_heap_caps.h"
#include "esp_bt.h"
#include "BluetoothA2DPSource.h"
#include "AudioTools.h"
#include "AudioTools/AudioCodecs/CodecMP3Helix.h"

// ---------- config ----------
static String WIFI_SSID, WIFI_PASS;
static const char* SERVER = "http://192.168.8.8:8088";
static String streamUrl;
static bool firstStation() {
  HTTPClient h; h.setTimeout(3500);
  if (!h.begin(String(SERVER)+"/api/stations")) return false;
  if (h.GET()!=200) { h.end(); return false; }
  JsonDocument doc; auto err=deserializeJson(doc,h.getString()); h.end();
  if(err) return false;
  const char* name=doc[0]["name"]; if(!name || !*name) return false;
  String enc; const char* hex="0123456789ABCDEF";
  for(const unsigned char* p=(const unsigned char*)name; *p; ++p) { unsigned char c=*p; if((c>='a'&&c<='z')||(c>='A'&&c<='Z')||(c>='0'&&c<='9')||c=='-'||c=='_'||c=='.'||c=='~') enc+=(char)c; else { enc+='%'; enc+=hex[c>>4]; enc+=hex[c&15]; } }
  streamUrl=String(SERVER)+"/api/stations/"+enc+"/stream?codec=mp3&bitrate=128";
  Serial.printf("[net] first station: %s\n",name); return true;
}
static const size_t MP3_RING   = 128 * 1024;          // ~8 s of 128 kbps MP3
static const size_t PCM_RING   = 64 * 1024;           // ~372 ms stereo PCM
static const size_t PCM_PRIME  = 32 * 1024;           // ~186 ms prebuffer
static const uint32_t STALL_MS = 4000;                // no bytes this long => reconnect

enum Route : uint8_t { ROUTE_INTERNAL = 0, ROUTE_BT = 1 };

// ---------- single-producer/single-consumer byte ring in PSRAM ----------
class PsRing {
 public:
  bool begin(size_t size, bool aligned = false) {
    aligned_ = aligned;
    buf_ = (uint8_t*)heap_caps_malloc(size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    cap_ = buf_ ? size : 0;
    return buf_ != nullptr;
  }
  size_t used() const {
    size_t h = head_.load(std::memory_order_acquire);
    size_t t = tail_.load(std::memory_order_acquire);
    return (h + cap_ - t) % cap_;
  }
  size_t free() const { return cap_ - 1 - used(); }
  size_t write(const uint8_t* d, size_t n) {          // producer only
    size_t h = head_.load(std::memory_order_relaxed);
    n = std::min(n, free());
    if (aligned_) n &= ~size_t(3);
    size_t first = std::min(n, cap_ - h);
    memcpy(buf_ + h, d, first);
    memcpy(buf_, d + first, n - first);
    head_.store((h + n) % cap_, std::memory_order_release);
    return n;
  }
  size_t read(uint8_t* d, size_t n) {                 // consumer only
    size_t t = tail_.load(std::memory_order_relaxed);
    n = std::min(n, used());
    size_t first = std::min(n, cap_ - t);
    memcpy(d, buf_ + t, first);
    memcpy(d + first, buf_, n - first);
    tail_.store((t + n) % cap_, std::memory_order_release);
    return n;
  }
 private:
  bool aligned_ = false;
  uint8_t* buf_ = nullptr;
  size_t cap_ = 0;
  std::atomic<size_t> head_{0}, tail_{0};
};

// ---------- globals ----------
static PsRing g_mp3, g_pcm;
static BluetoothA2DPSource a2dp;
static Preferences prefs;
static String g_spkName;
static std::atomic<uint8_t> g_route{ROUTE_BT};
static std::atomic<bool> g_resync{false};
static std::atomic<bool> g_primed{false};
static bool g_a2dpStarted = false;
static TaskHandle_t netHandle=nullptr, decHandle=nullptr;
static std::atomic<bool> btConnected{false};
static std::atomic<bool> btAudioReady{false};
static SemaphoreHandle_t g_popMx;
static QueueHandle_t g_snapQ;

struct Snap { int16_t s[512]; };                       // mono, oldest -> newest

// ---------- BLE memory check ----------
// Call BEFORE a2dp.start(). Heap delta is the dependable signal:
//   big gain (tens of KB)  -> BLE memory was still resident; this call freed it
//   ~0 gain with ESP_OK    -> someone already released it (library or core)
//   ESP_ERR_INVALID_STATE  -> controller was already initialised before this call
static void releaseBleMemory() {
  size_t before = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
  int st = (int)esp_bt_controller_get_status();
  esp_err_t err = esp_bt_controller_mem_release(ESP_BT_MODE_BLE);
  size_t after = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
  Serial.printf("[bt] ctrl status=%d mem_release(BLE)=%s internal heap %u -> %u (%+d)\n",
                st, esp_err_to_name(err), (unsigned)before, (unsigned)after,
                (int)after - (int)before);
}

// ---------- PCM consumer side ----------
static void publishSnap(const int16_t* st, size_t frames) {
  static int16_t win[512];
  static size_t wpos = 0;
  static Snap out;
  for (size_t i = 0; i < frames; i++) {
    win[wpos] = (int16_t)(((int)st[2 * i] + st[2 * i + 1]) >> 1);
    wpos = (wpos + 1) & 511;
  }
  static uint32_t last = 0;
  if (millis() - last < 33) return;
  last = millis();
  for (size_t i = 0; i < 512; i++) out.s[i] = win[(wpos + i) & 511];
  xQueueOverwrite(g_snapQ, &out);                      // never blocks
}

// Used by whichever consumer is active. Returns frames copied (may be 0).
static size_t popFrames(int16_t* dst, size_t frames, TickType_t wait) {
  if (xSemaphoreTake(g_popMx, wait) != pdTRUE) return 0;
  size_t avail = g_pcm.used() & ~3u;
  if (!g_primed.load()) {
    if (avail < PCM_PRIME) { xSemaphoreGive(g_popMx); return 0; }
    g_primed.store(true);
  }
  size_t n = std::min(frames * 4, avail);
  if (n == 0) { g_primed.store(false); xSemaphoreGive(g_popMx); return 0; }  // underrun: rebuffer
  g_pcm.read((uint8_t*)dst, n);
  publishSnap(dst, n / 4);
  xSemaphoreGive(g_popMx);
  return n / 4;
}

// Runs in the Bluetooth task: must be fast, never block.
static int32_t a2dpCb(Frame* f, int32_t n) {           // VERIFY: signature in your ESP32-A2DP version
  size_t got = 0;
  if (g_route.load() == ROUTE_BT) got = popFrames((int16_t*)f, n, 0);
  if (got < (size_t)n) memset((uint8_t*)f + got * 4, 0, ((size_t)n - got) * 4);
  return n;
}

// Bluetooth-only diagnostic build: internal speaker temporarily omitted.

// ---------- decoder ----------
class PcmSink : public Print {
 public:
  size_t write(uint8_t b) override { return write(&b, 1); }
  size_t write(const uint8_t* d, size_t n) override {
    size_t done = 0;
    while (done < n) {
      size_t w = g_pcm.write(d + done, n - done);
      done += w;
      if (g_resync.load()) return n;
      if (!w) vTaskDelay(pdMS_TO_TICKS(5));            // ring full: backpressure
    }
    return n;
  }
};

static void decTask(void*) {
  static uint8_t in[2048];
  static PcmSink sink;
  MP3DecoderHelix mp3;                                 // VERIFY: setOutput/begin/write/end names
  mp3.setOutput(sink);
  mp3.begin();
  for (;;) {
    if (g_resync.exchange(false)) { mp3.end(); mp3.begin(); }
    size_t n = g_mp3.read(in, sizeof(in));
    if (!n) { vTaskDelay(pdMS_TO_TICKS(10)); continue; }
    size_t off = 0;
    while (off < n) {
      size_t w = mp3.write(in + off, n - off);
      if (!w) vTaskDelay(1);
      off += w;
    }
    taskYIELD();                                       // keep the GUI responsive
  }
}

// ---------- network with automatic reconnect ----------
static void netTask(void*) {
  static uint8_t chunk[2048];
  uint32_t backoff = 500;
  int wifiTicks = 0;
  for (;;) {
    if (WiFi.status() != WL_CONNECTED) {
      vTaskDelay(pdMS_TO_TICKS(500));
      if (++wifiTicks > 20) { WiFi.disconnect(); WiFi.begin(WIFI_SSID.c_str(), WIFI_PASS.c_str()); wifiTicks = 0; }
      continue;
    }
    wifiTicks = 0;

    if (!streamUrl.length() && !firstStation()) { delay(2000); continue; }
    WiFiClient client;
    HTTPClient http;
    http.useHTTP10(true);                              // avoids chunked encoding in the stream
    http.setReuse(false);
    http.setConnectTimeout(3000);
    http.setTimeout(3000);
    if (!http.begin(client, streamUrl) || http.GET() != 200) {
      http.end();
      vTaskDelay(pdMS_TO_TICKS(backoff));
      backoff = std::min<uint32_t>(backoff * 2, 10000);
      continue;
    }
    backoff = 500;
    g_resync.store(true);                              // decoder restarts on the new stream
    Serial.println("[net] connected");

    WiFiClient* s = http.getStreamPtr();
    uint32_t last = millis();
    while (http.connected() || s->available()) {
      size_t room = g_mp3.free();
      if (room < 512) { last = millis(); vTaskDelay(pdMS_TO_TICKS(10)); continue; }
      int av = s->available();
      if (av <= 0) {
        if (millis() - last > STALL_MS) { Serial.println("[net] stalled"); break; }
        vTaskDelay(pdMS_TO_TICKS(5));
        continue;
      }
      int n = s->read(chunk, std::min<size_t>({(size_t)av, room, sizeof(chunk)}));
      if (n > 0) { g_mp3.write(chunk, n); last = millis(); }
    }
    http.end();
    Serial.println("[net] dropped, retrying");
    vTaskDelay(pdMS_TO_TICKS(backoff));                // PCM ring keeps playing meanwhile
  }
}

// ---------- Bluetooth + route switching ----------
static void startA2dpOnce() {
  if (g_a2dpStarted) return;
  // Let the A2DP library manage controller memory release.
  Serial.println("[bt] configuring A2DP");
  a2dp.set_auto_reconnect(false);                       // library reconnects to last peer
  Serial.printf("[bt] before start: heap=%u internal=%u largest=%u stack=%u\n", (unsigned)ESP.getFreeHeap(), (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT), (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT), (unsigned)uxTaskGetStackHighWaterMark(nullptr));
  Serial.println("[bt] starting A2DP"); Serial.flush();
  a2dp.set_on_connection_state_changed([](esp_a2d_connection_state_t state, void*) {
    btConnected.store(state == ESP_A2D_CONNECTION_STATE_CONNECTED);
    Serial.printf("[bt] connection state=%d internal=%u\n",(int)state,(unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT));
  },nullptr);
  a2dp.set_on_audio_state_changed([](esp_a2d_audio_state_t state, void*) {
    btAudioReady.store(state == ESP_A2D_AUDIO_STATE_STARTED);
    Serial.printf("[bt] audio state=%d\n",(int)state);
  },nullptr);
  a2dp.set_local_name("GTA VI Radio");
  a2dp.set_data_callback_in_frames(a2dpCb);
  a2dp.set_ssid_callback([](const char* name, esp_bd_addr_t, int) -> bool {
    Serial.printf("[bt] discovered: %s\n", name ? name : "(unknown)");
    return name && g_spkName.equalsIgnoreCase(name);
  });
  a2dp.start();
  Serial.println("[bt] A2DP start returned");
  a2dp.set_volume(80);
  g_a2dpStarted = true;
}

// ---------- Arduino entry points ----------
void setup() {
  Serial.begin(115200);
  delay(300);
  Serial.printf("\nAWC Radio v1.0.0-beta.26-exp.17 | build %s %s | ESP32-A2DP 1.8.7\n", __DATE__, __TIME__);
#ifdef AWC_GIT_SHA
  Serial.println("Git: " AWC_GIT_SHA);
#endif

  Preferences old; old.begin("awc-radio", true);
  WIFI_SSID=old.getString("ssid",""); WIFI_PASS=old.getString("password",""); old.end();
  if (!WIFI_SSID.length()) { Serial.println("No saved WiFi; restore beta.23 and configure WiFi first"); while(true) delay(1000); }
  prefs.begin("audio", false);
  g_spkName = "VAPPEBY Portable";
  g_route.store(ROUTE_BT);

  if (!g_mp3.begin(MP3_RING) || !g_pcm.begin(PCM_RING, true)) {
    Serial.println("PSRAM alloc failed");
    while (true) delay(1000);
  }
  g_popMx = xSemaphoreCreateMutex();
  g_snapQ = xQueueCreate(1, sizeof(Snap));

  if (!g_popMx || !g_snapQ) { Serial.println("RTOS allocation failed"); while (true) delay(1000); }
  if (g_route.load() == ROUTE_BT) startA2dpOnce();
  Serial.println("[bt] waiting for speaker connection before WiFi and decoder");
  while (!btConnected.load()) { delay(1000); }
  delay(1000);
  Serial.printf("[bt] connected; internal=%u largest=%u\n",(unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT),(unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT));
  Serial.println("[net] starting WiFi after Bluetooth");
  WiFi.mode(WIFI_STA);
  WiFi.setSleep(true);
  WiFi.setAutoReconnect(true);
  WiFi.begin(WIFI_SSID.c_str(), WIFI_PASS.c_str());

  if (xTaskCreatePinnedToCore(netTask, "net", 6144, nullptr, 2, &netHandle, 1) != pdPASS ||
      xTaskCreatePinnedToCore(decTask, "dec", 12288, nullptr, 1, &decHandle, 1) != pdPASS) {
    Serial.println("Audio task allocation failed");
    while (true) delay(1000);
  }
}

void loop() {                                          // GUI task (core 1, priority 1)
  static uint32_t last = 0;
  if (millis() - last >= 5000) {
    last = millis();
    Serial.printf("stack remaining net=%u dec=%u largest=%u\n",(unsigned)(netHandle?uxTaskGetStackHighWaterMark(netHandle):0),(unsigned)(decHandle?uxTaskGetStackHighWaterMark(decHandle):0),(unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT));
    Serial.printf("internal free=%u MP3=%u PCM=%u\n", (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL), (unsigned)g_mp3.used(), (unsigned)g_pcm.used());
  }

  Snap s;
  if (xQueueReceive(g_snapQ, &s, 0) == pdTRUE) {
    // run FFT here (arduinoFFT or esp-dsp), not in the audio callbacks, then draw bars.
    // Visuals lead the audible sound on Bluetooth by roughly 150-300 ms: delay the
    // drawing by queueing a few snapshots if you want them to line up.
  }
  delay(10);
}