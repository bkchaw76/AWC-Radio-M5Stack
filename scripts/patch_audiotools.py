from pathlib import Path
Import("env")
root = Path(env.subst("$PROJECT_LIBDEPS_DIR")) / env.subst("$PIOENV")
matches = list(root.glob("*/src/AudioTools/Communication/HTTP/HttpRequest.h"))
if len(matches) != 1:
    raise RuntimeError(f"Expected one AudioTools HttpRequest.h, found {matches}")
p = matches[0]
s = p.read_text()
old = "request_header.put(HOST_C, host_name);"
new = """char awc_host[256];
    snprintf(awc_host, sizeof(awc_host), "%s:%d", host_name, (int)url.port());
    request_header.put(HOST_C, awc_host);"""
if new not in s:
    if s.count(old) != 1:
        raise RuntimeError("AudioTools Host patch target changed")
    p.write_text(s.replace(old, new))
print("AWC: AudioTools Host header port patch applied")

def replace_once(s, old, new):
    if new in s:
        return s
    if s.count(old) != 1:
        raise RuntimeError("AWC BT patch target changed: " + old)
    return s.replace(old, new)

# WG.04.5: avoid startup of C++ console streams from the pinned collection
# header. Keep stream types and operators available to other headers.
def patch_bit_vector(source):
    old = "#include <iostream>"
    new = "#include <istream>\n#include <ostream>"
    if new in source and old not in source:
        return source
    if source.count(old) != 1 or "class BitVector" not in source or "std::" in source:
        raise RuntimeError("Review the pinned BitVector includes")
    return source.replace(old, new)


bit_vector, = root.glob("*/src/AudioTools/CoreAudio/AudioBasic/Collections/BitVector.h")
bit_vector.write_text(patch_bit_vector(bit_vector.read_text()))

# .45: only the persistent radio request opts in. Leave every other
# request, including catalogue, logos and plain HTTP bodies, on stock paths.
def patch_radio_http(http_dir, source):
    (http_dir / "RadioChunks.h").write_bytes((source / "RadioChunks.h").read_bytes())
    p = http_dir / "HttpRequest.h"
    s = p.read_text()
    s = replace_once(s, '#include "HttpChunkReader.h"',
                     '#include "HttpChunkReader.h"\n#include "RadioChunks.h"')
    s = replace_once(s, "  HttpRequest() = default;", """  HttpRequest() = default;
  ::RadioChunks* awcReader = nullptr;
  bool awcChunked() { return awcReader && reply_header.isChunked(); }""")
    s = replace_once(s, "      return chunk_reader.available();",
                     """      if (awcReader) return awcReader->available(*client_ptr);
      return chunk_reader.available();""")
    s = replace_once(s, "      return chunk_reader.read(*client_ptr, str, len);",
                     """      if (awcReader) return len > 0 ? awcReader->read(*client_ptr, str, len) : 0;
      return chunk_reader.read(*client_ptr, str, len);""")
    s = replace_once(s, "      if (!chunk_reader.open(*client_ptr)) {",
                     """      if (awcReader) {
        awcReader->reset(true);
      } else if (!chunk_reader.open(*client_ptr)) {""")
    p.write_text(s)
    p = http_dir / "URLStream.h"
    s = p.read_text()
    s = replace_once(s, '    while (request.reply().isRedirectStatus()) {',
                     '''    unsigned awcRedirects = 0;
    while (request.reply().isRedirectStatus()) {
      if (++awcRedirects > 3) return -1;''')
    s = replace_once(s, '        url.setUrl(redirect_url);',
                     '''        if (strncmp(redirect_url, "http://", 7)) return -1;
        url.setUrl(redirect_url);''')
    # begin() normally polls for first data before returning. Let the radio
    # task own the first header too, including when a boundary holds reads.
    old = "if (content_length >= 0 && wait_for_data) {"
    new = "if (content_length >= 0 && wait_for_data && !request.awcChunked()) {"
    if s.count(old) + s.count(new) != 2:
        raise RuntimeError("Unexpected URLStream first-data gates")
    p.write_text(s.replace(old, new))


patch_radio_http(matches[0].parent, Path(env.subst("$PROJECT_DIR")) / "src")

# Restartable shutdown for pinned ESP32-A2DP v1.8.7: deinit without releasing Classic BT.
matches = list(root.glob("*/src/BluetoothA2DPCommon.cpp"))
if len(matches) != 1:
    raise RuntimeError("Expected one BluetoothA2DPCommon.cpp")
p = matches[0]
s = p.read_text()
s = replace_once(s, "  clean_last_connection();\n  log_free_heap();", "  if (release_memory) clean_last_connection();\n  log_free_heap();")
s = replace_once(s, '  if (release_memory) {\n    ESP_LOGI(BT_AV_TAG, "disable bluetooth");', '  {\n    ESP_LOGI(BT_AV_TAG, "disable bluetooth");')
s = replace_once(s, '    // after a release memory - a restart will not be possible', '    if (release_memory) {\n    // after a release memory - a restart will not be possible')
s = replace_once(s, '    is_start_disabled = true;\n  }', '    is_start_disabled = true;\n    }\n  }')
p.write_text(s)
matches = list(root.glob("*/src/BluetoothA2DPSource.cpp"))
if len(matches) != 1:
    raise RuntimeError("Expected one BluetoothA2DPSource.cpp")
p = matches[0]
s = p.read_text()
s = replace_once(s, "      connection_state = a2d->conn_stat.state;", '      if (a2d->conn_stat.state == ESP_A2D_CONNECTION_STATE_DISCONNECTED) ESP_LOGW(BT_AV_TAG, "AWC disconnect reason=%d", (int)a2d->conn_stat.disc_rsn);\n      connection_state = a2d->conn_stat.state;')
# Observe only already-delivered source events. Never initiate name reads,
# scans, RSSI requests or additional connections. Leave SDK archives intact.
s = replace_once(s, "    get_name_from_eir(eir, s_peer_bdname, nullptr);",
    "    const bool awcNamed = get_name_from_eir(eir, s_peer_bdname, nullptr);")
s = replace_once(s, "      set_last_connection(peer_bd_addr);", """      set_last_connection(peer_bd_addr);
      extern void awcStatusName(const uint8_t*, const char*);
      if (awcNamed) awcStatusName(peer_bd_addr, (const char*)s_peer_bdname);""")
s = replace_once(s, "      if (connection_state_callback != nullptr) {", """      extern void awcStatusAddress(const uint8_t*);
      awcStatusAddress(a2d->conn_stat.state == ESP_A2D_CONNECTION_STATE_CONNECTED
                       ? a2d->conn_stat.remote_bda : nullptr);
      if (connection_state_callback != nullptr) {""")
import runpy
devices = runpy.run_path(str(Path(env.subst("$PROJECT_DIR")) / "scripts/bt_devices.py"))
p.write_text(devices["patch"](s))
print("AWC: restartable Bluetooth shutdown and reason logging applied")

# Do not launch BtAppT without its queue.
common_bt, = root.glob("*/src/BluetoothA2DPCommon.cpp")
common_bt.write_text(replace_once(common_bt.read_text(), "  if (app_task_handle == nullptr) {",
    "  if (app_task_queue && app_task_handle == nullptr) {"))

# PCM diagnostics: counters only, no logging or allocation in audio callback.
matches = list(root.glob("*/src/AudioTools/Communication/A2DPStream.h"))
if len(matches) != 1:
    raise RuntimeError("Expected one A2DPStream.h")
p = matches[0]
s = p.read_text()
(p.parent / "BtPacing.h").write_bytes((Path(env.subst("$PROJECT_DIR")) / "src/BtPacing.h").read_bytes())
s = replace_once(s, '#include "AudioToolsConfig.h"', '#include "BtPacing.h"\n#include "AudioToolsConfig.h"')
s = replace_once(s, "static bool is_a2dp_active = false;", """static bool is_a2dp_active = false;
static ::BtPacing awc_pacing;
struct AwcPcmStats {
    ::BtPacing::Shortages shortages;
    uint32_t calls=0, underruns=0, missing=0, min_fill=UINT32_MAX;
    uint32_t max_gap=0, last_call=0, max_read=0, short_writes=0, dropped=0;
};
static portMUX_TYPE awc_pcm_mux=portMUX_INITIALIZER_UNLOCKED;
static AwcPcmStats awc_pcm;
static AwcPcmStats awc_pcm_snapshot() {
    portENTER_CRITICAL(&awc_pcm_mux);
    AwcPcmStats result=awc_pcm;
    uint32_t last=awc_pcm.last_call;
    awc_pcm=AwcPcmStats{};
    awc_pcm.last_call=last;
    portEXIT_CRITICAL(&awc_pcm_mux);
    return result;
}""")
s = replace_once(s, "                result_len = a2dp_buffer.readArray((uint8_t*)data, len);", """                const auto pacingSample=awc_pacing.sample();
                uint32_t started=millis();
                uint32_t fill=a2dp_buffer.available();
                result_len = a2dp_buffer.readArray((uint8_t*)data, len);
                uint32_t elapsed=millis()-started;
                if (result_len > 0)
                    awc_pcm_played.store(awc_pcm_note_pull(result_len), std::memory_order_release);
                portENTER_CRITICAL(&awc_pcm_mux);
                ++awc_pcm.calls;
                if(fill<awc_pcm.min_fill) awc_pcm.min_fill=fill;
                if(awc_pcm.last_call && started-awc_pcm.last_call>awc_pcm.max_gap)
                    awc_pcm.max_gap=started-awc_pcm.last_call;
                awc_pcm.last_call=started;
                if(elapsed>awc_pcm.max_read) awc_pcm.max_read=elapsed;
                if(result_len<len) {
                    awc_pcm.shortages.note(pacingSample,started,fill);
                    if(pacingSample.lastMs) awc_pacing.shortage(started);
                    ++awc_pcm.underruns; awc_pcm.missing+=len-(result_len>0?result_len:0); }
                portEXIT_CRITICAL(&awc_pcm_mux);""")
s = replace_once(s, "if (timeout <= 0) return 0;", """if (timeout <= 0) {
                           portENTER_CRITICAL(&awc_pcm_mux);
                           ++awc_pcm.short_writes; awc_pcm.dropped+=len;
                           portEXIT_CRITICAL(&awc_pcm_mux);
                           return 0;
                       }""")
s = replace_once(s, "if (config.mode == TX_MODE){\n                // at 80%", "unsigned awc_polls = 0;\n            if (config.mode == TX_MODE){\n                // at 80%")
s = replace_once(s, "delay(wait_time);", "++awc_polls; delay(wait_time);")
s = replace_once(s, "size_t result = a2dp_buffer.writeArray(data, len);", """size_t result = a2dp_buffer.writeArray(data, len);
            if(result) awc_pacing.published(millis(),awc_polls);
            if(result<len) {
                portENTER_CRITICAL(&awc_pcm_mux);
                ++awc_pcm.short_writes; awc_pcm.dropped+=len-result;
                portEXIT_CRITICAL(&awc_pcm_mux);
            }""")
p.write_text(s)
print("AWC: PCM callback diagnostics applied")

# Honor the externally supplied Client instead of allocating a default WiFiClient.
paths = list(root.glob("*/src/AudioTools/Communication/HTTP/URLStream.h"))
if len(paths) != 1:
    raise RuntimeError(f"Expected one URLStream.h, found {paths}")
p = paths[0]
s = p.read_text()
old = "Client& getClient(bool isSecure) {"
new = old + "\n    if (client != nullptr) return *client;"
if new not in s:
    if s.count(old) != 1:
        raise RuntimeError("URLStream getClient patch target changed")
    p.write_text(s.replace(old, new))
print("AWC: URLStream external client binding fixed")

# Runtime output selection may retry Bluetooth startup after an allocation
# failure. Clear BufferRTOS's cached size so that retry actually allocates.
matches = list(root.glob("*/src/AudioTools/Concurrency/RTOS/BufferRTOS.h"))
if len(matches) != 1:
    raise RuntimeError("Expected one BufferRTOS.h")
p = matches[0]
s = p.read_text()
s = replace_once(s, "      result = setup();\n    }", "      result = setup();\n      if (!result) end();\n    }")
p.write_text(s)
print("AWC: failed Bluetooth PCM ring allocation can be retried")

# TX callback must never wait for PCM during an HTTP outage.
paths = list(root.glob("*/src/AudioTools/Communication/A2DPStream.h"))
if len(paths) != 1:
    raise RuntimeError("Expected one A2DPStream.h for nonblocking PCM")
p = paths[0]
s = p.read_text()
# The speaker may be consuming this ring while the one-time controller
# startup runs. TX already owns a preallocated 15,361-byte nonblocking ring.
s = replace_once(s, "if (!a2dp_buffer.resize(cfg.buffer_size))", "if (cfg.mode != TX_MODE && !a2dp_buffer.resize(cfg.buffer_size))")
s = replace_once(s, "            switch (cfg.mode){\n                case TX_MODE:", """            if (cfg.mode != TX_MODE) a2dp_buffer.setReadMaxWait(portMAX_DELAY);
            switch (cfg.mode){
                case TX_MODE:""")
s = replace_once(s, """                // provide silence data
                if (config.silence_on_nodata && result_len == 0){
                    memset(data,0, len);
                    result_len = len;
                }""", """                // Preserve real underrun counters above, then pad the missing PCM.
                if (result_len < len) {
                    if (result_len < 0) result_len = 0;
                    memset(data + result_len, 0, len - result_len);
                    result_len = len;
                }""")
p.write_text(s)
print("AWC: nonblocking TX PCM callback with silence padding applied")

# Keep one PSRAM PCM stream buffer and fence its two potential consumers.
p = paths[0]
s = p.read_text()
s = replace_once(s, '#include "AudioToolsConfig.h"', '''#include "AudioToolsConfig.h"
#include <atomic>
#include <esp_heap_caps.h>''')
s = replace_once(s, "static BufferRTOS<uint8_t>a2dp_buffer{0, A2DP_BUFFER_SIZE, portMAX_DELAY, portMAX_DELAY};", """class AwcPcmAllocator final : public Allocator {
public:
    void* allocate(size_t bytes) override {
        return heap_caps_calloc(1, bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    }
};
static AwcPcmAllocator awc_pcm_allocator;
static BufferRTOS<uint8_t> a2dp_buffer{
    0, A2DP_BUFFER_SIZE, portMAX_DELAY, 0, awc_pcm_allocator};
static_assert(A2DP_BUFFER_SIZE * A2DP_BUFFER_COUNT == 15360, "Keep the existing PCM capacity");
static bool awc_pcm_init() {
    return a2dp_buffer.resize(A2DP_BUFFER_SIZE * A2DP_BUFFER_COUNT);
}

enum class AwcPcmReader : uint32_t { None, Bluetooth, Speaker };
static constexpr uint32_t awc_pcm_busy = 4;
// A reader claims its selected mode and busy bit in the same CAS. The decode
// task removes the selected mode before waiting for any in-flight read.
static std::atomic<uint32_t> awc_pcm_owner{0};
static bool awc_pcm_claim(AwcPcmReader reader) {
    uint32_t expected = static_cast<uint32_t>(reader);
    return awc_pcm_owner.compare_exchange_strong(
        expected, expected | awc_pcm_busy, std::memory_order_acquire, std::memory_order_relaxed);
}
static void awc_pcm_release() {
    awc_pcm_owner.fetch_and(~awc_pcm_busy, std::memory_order_release);
}
static void awc_pcm_pause() {
    awc_pcm_owner.fetch_and(awc_pcm_busy, std::memory_order_acq_rel);
    while (awc_pcm_owner.load(std::memory_order_acquire) & awc_pcm_busy) delay(1);
}
static void awc_pcm_resume(AwcPcmReader reader) {
    awc_pcm_owner.store(static_cast<uint32_t>(reader), std::memory_order_release);
}""")
s = replace_once(s, "static bool is_a2dp_active = false;", "static std::atomic<bool> is_a2dp_active{false};")
s = replace_once(s, """            // at first call we start with some empty data
            if (is_a2dp_active){""", """            // In speaker mode the Bluetooth link stays up and gets silence.
            const bool owns_pcm = awc_pcm_claim(AwcPcmReader::Bluetooth);
            if (owns_pcm && is_a2dp_active){""")
s = replace_once(s, '            LOGD("a2dp_stream_source_sound_data: %d -> %d", len, result_len);',
    '            if (owns_pcm) awc_pcm_release();\n            LOGD("a2dp_stream_source_sound_data: %d -> %d", len, result_len);')
p.write_text(s)
print("AWC: shared PSRAM PCM buffer and exclusive readers")

# Observe real PCM at the existing reader boundary. Counters wrap modulo 2^32.
# Only the selected reader advances the pull cursor, and clears hold its lease.
s = p.read_text()
s = replace_once(s, "static std::atomic<uint32_t> awc_pcm_owner{0};", """static std::atomic<uint32_t> awc_pcm_owner{0};
static uint32_t awc_pcm_pulled = 0, awc_pcm_cut = 0;
static std::atomic<uint32_t> awc_pcm_played{0};
static inline uint32_t awc_pcm_note_pull(size_t count) {
    return awc_pcm_pulled += count;
}
static inline void awc_pcm_discard_ring() {
    awc_pcm_note_pull(a2dp_buffer.available());
    ++awc_pcm_cut;
}""")
p.write_text(s)
print("AWC: playback byte cursor for positioned metadata")

# Observe transport changes alongside the existing TX connection callback.
# Do not replace AudioTools' callback or change the A2DP start policy.
s = p.read_text()
s = replace_once(s, "static std::atomic<bool> is_a2dp_active{false};", """static std::atomic<bool> is_a2dp_active{false};
static void (*awc_a2dp_connection_observer)(esp_a2d_connection_state_t) = nullptr;""")
s = replace_once(s, """        static void a2dp_state_callback(esp_a2d_connection_state_t state, void *caller){
            TRACED();
            A2DPStream *self = (A2DPStream*)caller;""", """        static void a2dp_state_callback(esp_a2d_connection_state_t state, void *caller){
            TRACED();
            A2DPStream *self = (A2DPStream*)caller;
            if (self->config.mode == TX_MODE && awc_a2dp_connection_observer)
                awc_a2dp_connection_observer(state);""")
p.write_text(s)
print("AWC: TX connection events feed the decoder media gate")

# Bluetooth-only radio does not need hardware RTC initialization or clock sync.
# Remove the references at compile time so unused libc time code can be collected.
matches = list(root.glob("*/src/M5Unified.inl"))
if len(matches) != 1:
    raise RuntimeError("Expected one M5Unified.inl")
p = matches[0]
s = p.read_text()
start = "    if (cfg.internal_rtc && In_I2C.isEnabled())"
end = "    if (cfg.internal_imu && In_I2C.isEnabled())"
marker = "    // AWC: RTC initialization omitted in radio test.\n"
if marker not in s:
    a = s.index(start)
    b = s.index(end, a)
    s = s[:a] + marker + s[b:]
    p.write_text(s)
print("AWC: M5Unified RTC initialization and system clock sync omitted")

# The failed map attributes strftime to Print.cpp.o and libstdc++ time_members.o.
# Keep SDK logging's localtime/tzset path in IRAM and place only formatting code
# and its Xtensa literals in flash. Use a build-local copy of the SDK script.
framework = env.PioPlatform().get_package_dir("framework-arduinoespressif32")
sdk_sections = Path(framework) / "tools" / "sdk" / "esp32" / "ld" / "sections.ld"
sections = sdk_sections.read_text()
strftime_code = "*libc.a:lib_a-strftime.*(.literal .literal.* .text .text.*)"
flash_start = "\n    _text_start = ABSOLUTE(.);"
if sections.count(strftime_code) != 1 or sections.count(flash_start) != 1:
    raise RuntimeError(
        f"Unexpected ESP32 linker rules in {sdk_sections}: "
        f"strftime={sections.count(strftime_code)}, flash start={sections.count(flash_start)}"
    )
sections = sections.replace(strftime_code, "")
sections = sections.replace(flash_start, f"{flash_start}\n    {strftime_code}")

# .42 has 36 bytes of IRAM spare. The added preferred allocator and task
# lookup need IRAM. Keep them there and place mktime with strftime in flash.
calendar_code = "*libc.a:lib_a-mktime.*(.literal .literal.* .text .text.*)"
if sections.count(calendar_code) != 1:
    raise RuntimeError("Unexpected mktime linker rule")
sections = sections.replace(calendar_code, "")
sections = sections.replace(flash_start, f"{flash_start}\n    {calendar_code}")

local_sections = Path(env.subst("$BUILD_DIR")) / sdk_sections.name
local_sections.parent.mkdir(parents=True, exist_ok=True)
if not local_sections.exists() or local_sections.read_text() != sections:
    local_sections.write_text(sections)
env.Prepend(LIBPATH=[str(local_sections.parent.resolve())])
env.Depends("$BUILD_DIR/$PROGNAME$PROGSUFFIX", str(local_sections))
print("AWC: mktime and strftime code and literals moved from IRAM to flash")

# Apply per-file GCC optimization to Helix C sources without a manifest.
helix = [p for p in root.iterdir() if p.is_dir() and "helix" in p.name.lower()]
if len(helix) != 1:
    raise RuntimeError(f"Expected one Helix library directory: {helix}")
sources = list((helix[0] / "src").rglob("*.c"))
if not sources:
    raise RuntimeError("No Helix C sources found")
marker = '#pragma GCC optimize ("O3")\n'
for p in sources:
    s = p.read_text(encoding="latin-1")
    if not s.startswith(marker):
        p.write_text(marker + s, encoding="latin-1")
print(f"AWC: Helix O3 pragma applied to {len(sources)} C sources")

# Record the first compressed byte of each successful AAC frame before its PCM
# callback. Accepted input includes lookahead; the unconsumed frame buffer
# includes both the current frame and that lookahead.
common, = (helix[0] / "src").rglob("CommonHelix.h")
decoder, = (helix[0] / "src").rglob("AACDecoderHelix.h")
s = common.read_text(encoding="latin-1")
s = replace_once(s, "    frame_counter = 0;", "    frame_counter = 0;\n    awc_input_bytes = 0;")
s = replace_once(s, "  bool active = false;", """  uint32_t awc_input_bytes = 0;
  uint32_t awc_frame_offset() { return awc_input_bytes - decodableBytes(); }
  bool active = false;""")
s = replace_once(s, "      result += frame_buffer.writeArray(data + result, in_size - result);", """      const size_t appended = frame_buffer.writeArray(data + result, in_size - result);
      awc_input_bytes += appended;
      result += appended;""")
common.write_text(s, encoding="latin-1")
s = decoder.read_text(encoding="latin-1")
s = replace_once(s, "namespace libhelix {", "extern void awcAacFramePosition(uint32_t offset);\n\nnamespace libhelix {")
s = replace_once(s, "      provideResult(info);", """      if (info.outputSamps > 0) {
        const int prefix = findSynchWord();
        ::awcAacFramePosition(awc_frame_offset() + (prefix > 0 ? prefix : 0));
      }
      provideResult(info);""")
decoder.write_text(s, encoding="latin-1")
print("AWC: Helix frame position observer applied")

# U8g2's Unicode records are sorted. On a miss, do not scan later glyphs
# before the existing font fallback selects the next font.
gfx_sources = list(root.glob("*/src/lgfx/v1/lgfx_fonts.cpp"))
if len(gfx_sources) != 1:
    raise RuntimeError("Expected one M5GFX lgfx_fonts.cpp for the Unicode lookup fix")
gfx_source = gfx_sources[0]
gfx_text = gfx_source.read_text(encoding="utf-8")
gfx_text = replace_once(gfx_text,
    "        if ( e == encoding ) { return font + 3; }  /* skip encoding and glyph size */",
    """        if ( e == encoding ) { return font + 3; }  /* skip encoding and glyph size */
        if ( e > encoding ) { break; }""")
gfx_source.write_text(gfx_text, encoding="utf-8")
print("AWC: M5GFX Unicode glyph misses stop at the next sorted code point")
