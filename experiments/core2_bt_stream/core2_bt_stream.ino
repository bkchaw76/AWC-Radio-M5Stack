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

#include <M5Unified.h>
#include <WiFi.h>
#include <HTTPClient.h>
#include <Preferences.h>
#include <atomic>
#include <algorithm>
#include "esp_heap_caps.h"
#include "esp_bt.h"
#include "BluetoothA2DPSource.h"
#include "AudioTools.h"
#include "AudioTools/AudioCodecs/CodecMP3Helix.h"

// ---------- config ----------
static const char*  WIFI_SSID  = "SSID";
static const char*  WIFI_PASS  = "PASSWORD";
static const char*  STREAM_URL = "http://192.168.1.50:8000/stream.mp3";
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

static void spkTask(void*) {
  static int16_t bufs[3][1024 * 2];                    // 1 playing + 1 queued + 1 free
  int idx = 0;
  for (;;) {
    if (g_route.load() != ROUTE_INTERNAL) { vTaskDelay(pdMS_TO_TICKS(20)); continue; }
    size_t got = popFrames(bufs[idx], 1024, pdMS_TO_TICKS(10));
    if (!got) { vTaskDelay(pdMS_TO_TICKS(10)); continue; }
    // playRaw returns false while the channel's queue is full
    while (!M5.Speaker.playRaw(bufs[idx], got * 2, 44100, true, 1, 0)) {
      if (g_route.load() != ROUTE_INTERNAL) break;
      vTaskDelay(pdMS_TO_TICKS(2));
    }
    idx = (idx + 1) % 3;
  }
}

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
      if (++wifiTicks > 20) { WiFi.disconnect(); WiFi.begin(WIFI_SSID, WIFI_PASS); wifiTicks = 0; }
      continue;
    }
    wifiTicks = 0;

    WiFiClient client;
    HTTPClient http;
    http.useHTTP10(true);                              // avoids chunked encoding in the stream
    http.setReuse(false);
    http.setConnectTimeout(3000);
    http.setTimeout(3000);
    if (!http.begin(client, STREAM_URL) || http.GET() != 200) {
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
  releaseBleMemory();
  a2dp.set_auto_reconnect(true);                       // library reconnects to last peer
  a2dp.set_volume(80);
  a2dp.start(g_spkName.c_str(), a2dpCb);               // name from NVS
  g_a2dpStarted = true;
}

void audioSetRoute(Route r) {                          // call from the GUI task
  if (r == g_route.load()) return;
  g_route.store(r);
  g_primed.store(false);                               // re-prime on the new sink
  prefs.putUChar("route", r);                          // flash write: only on change
  if (r == ROUTE_INTERNAL) {
    if (g_a2dpStarted) {
      a2dp.set_auto_reconnect(false);                  // otherwise it reconnects itself
      a2dp.disconnect();                               // VERIFY: exists in your version
    }
  } else {
    M5.Speaker.stop();
    if (!g_a2dpStarted) startA2dpOnce();
    else { a2dp.set_auto_reconnect(true); a2dp.reconnect(); }   // VERIFY
  }
}

// ---------- Arduino entry points ----------
void setup() {
  auto cfg = M5.config();
  M5.begin(cfg);
  Serial.begin(115200);

  prefs.begin("audio", false);
  g_spkName = prefs.getString("spk", "VAPPEBY");
  g_route.store(prefs.getUChar("route", ROUTE_BT));

  if (!g_mp3.begin(MP3_RING) || !g_pcm.begin(PCM_RING, true)) {
    Serial.println("PSRAM alloc failed");
    M5.Display.println("PSRAM alloc failed");
    while (true) delay(1000);
  }
  g_popMx = xSemaphoreCreateMutex();
  g_snapQ = xQueueCreate(1, sizeof(Snap));

  if (!g_popMx || !g_snapQ) { Serial.println("RTOS allocation failed"); while (true) delay(1000); }
  WiFi.mode(WIFI_STA);
  WiFi.setSleep(false);
  WiFi.setAutoReconnect(true);
  WiFi.begin(WIFI_SSID, WIFI_PASS);

  if (g_route.load() == ROUTE_BT) startA2dpOnce();     // internal-only boots skip Bluedroid entirely

  if (xTaskCreatePinnedToCore(netTask, "net", 8192, nullptr, 2, nullptr, 1) != pdPASS ||
      xTaskCreatePinnedToCore(decTask, "dec", 16384, nullptr, 1, nullptr, 1) != pdPASS ||
      xTaskCreatePinnedToCore(spkTask, "spk", 4096, nullptr, 2, nullptr, 1) != pdPASS) {
    Serial.println("Audio task allocation failed");
    while (true) delay(1000);
  }
}

void loop() {                                          // GUI task (core 1, priority 1)
  M5.update();
  if (M5.BtnA.wasPressed())
    audioSetRoute(g_route.load() == ROUTE_BT ? ROUTE_INTERNAL : ROUTE_BT);

  Snap s;
  if (xQueueReceive(g_snapQ, &s, 0) == pdTRUE) {
    // run FFT here (arduinoFFT or esp-dsp), not in the audio callbacks, then draw bars.
    // Visuals lead the audible sound on Bluetooth by roughly 150-300 ms: delay the
    // drawing by queueing a few snapshots if you want them to line up.
  }
  delay(10);
}