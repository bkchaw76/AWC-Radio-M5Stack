# AWC-Radio-M5Stack development

## Core2 firmware baseline

- Use 03.1.28 as the active Core2 baseline. The tested firmware is commit `97f2c456b4f7dd7a605750a2f4ae9cd9a6bd26e2` on `test/audiotools-aac-03128-psram-buffer`.
- Keep Wi-Fi modem sleep enabled on this Core2 with the existing Bluetooth A2DP configuration. Preserve the 03.1.28 `WiFi.setSleep(true)` calls and their ordering. Do not use `WiFi.setSleep(false)` or `esp_wifi_set_ps(WIFI_PS_NONE)` before A2DP initialization. Do not try disabling modem sleep after Bluetooth initialization as a workaround unless explicitly authorized in a separate investigation.

## Failed experiment 03.1.29

Firmware commit `235b0ddda1afe3900f79acf8374c4289a742b8d5` disabled Wi-Fi modem sleep before A2DP startup. The radio connected to Wi-Fi with `WIFI_PS_NONE (0)`, then reproducibly aborted during `a2dp.begin(cfg)` and rebooted on this Core2. Treat the 03.1.29 build as a failed experiment and use the verified 03.1.28 firmware for rollback.

The exact 03.1.29 ELF (SHA-256 `5e0c03b76d5673776b59f753ce58c0c47d1fa506a8100c6be90bef83bda5a49e`) resolves PC `0x401fdc94` to `coex_core_enable+0x58` in `libcoexist.a(coexist_core.o)`. The instruction calls `abort()` after `coex_core_condition_check()` returns false. The check's embedded diagnostic requires Wi-Fi modem sleep when Wi-Fi and Bluetooth are both enabled.

- [Verified 03.1.28 firmware build](https://github.com/bkchaw76/AWC-Radio-M5Stack/actions/runs/48814223339)
- [03.1.29 symbols used for the crash analysis](https://github.com/bkchaw76/AWC-Radio-M5Stack/actions/runs/48817480744/artifacts/16539497337)
- [Related Espressif coexistence issue](https://github.com/espressif/esp-idf/issues/9595)

## Core2 03.1.43 isolated Bluetooth experiment

- Based on .42 at 3c2cdbb233e3b52ba55d48e5a5a88480f368e51f. Keep the .39 and .42 recovery ZIPs. The test branch is not a stable release.
- Build once through the AudioTools GitHub Actions workflow. Never build locally. Stop on an SDK mismatch. No automatic retry, framework upgrade or fallback to stock Bluedroid.
- Stock Arduino-ESP32 2.0.17 package 3.20017.241212+sha.dcc1105b, ESP-IDF 4.4.7 commit 38eeba213aa695aabfd6d89aa9f5078dbe5a94c3, Xtensa GCC 8.4.0. The sole configuration delta is CONFIG_BT_ALLOCATION_FROM_SPIRAM_FIRST=y. Rebuild libbt.a, retain libbtdm_app.a and every other SDK archive. Keep both the top-level SDK config and Core2 dio_qspi header identical to their respective baselines except for the flag.
- The workflow selects the pinned ESP-IDF image on a cache miss. Its exact cache key hashes both bt_sdk scripts independently of firmware version. GitHub caches are branch scoped. For another branch, a trusted matching SDK artifact may be reused via manual workflow inputs sdk_run and sdk_hash (the archive library SHA256 from the verified build log). Do not dispatch a second run for a push build. Check the object list, allocator relocations and linked ELF even on a cache hit.
- The .42 IRAM map has only 36 bytes spare. Keep new task lookup and preferred allocation routines in IRAM. In the build-local linker script place mktime and its literals with strftime in flash. Its .42 references are FAT, WPA and M5Unified. Recheck the map before changing these dependencies.
- Retain Wi-Fi modem sleep, watchdog, dual-mode controller, profiles including Mesh, existing BLE release policy, task stacks and scheduling, global 4096-byte allocation threshold, PCM, SBC, speaker DSP, UI and metadata. Preserve .42 artwork safety limits and disabled album SD cache. No BTstack or server changes.
- Compare internal free/minimum/largest and PSRAM before and after A2DP, at STARTED playback and after reconnection. [BT STACK] reports minimum remaining bytes on the first playing statistics tick per generation and at most once a minute thereafter. -1 means task not found. No continuous tracing.
- Validate cold Bluetooth and speaker boots, remembered receiver and volume, reconnect, station changes, Singapore and GTA text, artwork across songs, SD station logos, output switching both ways and sustained playback. Record [ART SAFE] separately. A run with artwork suspended cannot establish active artwork stability. Check watchdog, underruns, short writes, losses and recovery counters. Treat 40 KiB free as a measurement goal, not an assumed saving.

## 03.1.44 experimental SD artwork cache

- Roll back to .43 at cd18af28cb549fd016165564b62417373af79d90. Reuse its exact verified Bluetooth archive from run 48905121270 and keep the SDK and playback checks above.
- Album caching is enabled for this experiment. Keep the .41 CRC prefix and filename. Never return to per-KiB open/close. Only the display task may access the cache. Keep driver yields scoped to album operations and the historical heap cutoff intact.
- Test a miss then a hit after reboot, switching during a write, absent/full/slow SD, eviction, both outputs and sustained Bluetooth playback. Compare [ART SD], [ART DONE], [ART SAFE], audio counters and watchdog behavior against .43. Do not change GTA streaming here.

## 03.1.45 experimental incremental HTTP body reader

- Base and immediate rollback are .44 at 6e20f02ff1cd4e116366895d2126acf3a381065f. Retain .43 too. Use the unchanged verified PSRAM-first SDK artifact and linker checks. Only build via the experimental Actions branch.
- .44 Bluetooth reached 3h09m54s with 16 recoveries. Speaker reached 1h45m52s with none. Different runs cannot establish RF contention. Starvation also occurred with artwork off. HTTP line timeouts preceded some established-socket stalls. The pinned chunk reader can mark the response ended on a transient line timeout. The 401 logged immediately after HttpHeader timeout is generated locally.
- Only opt the radio request into incremental chunked body framing. Keep headers, plain bodies, station catalogue and logos on the existing path. Limit framing work to 64 bytes per poll, 1024 bytes per line and 4096 trailer bytes. Retain partial framing and payload until progress, a protocol error, end or existing recovery. Never publish framing as AAC or mix sessions across decoder resets.
- [HTTP RX] full and boundary count intentional paused polls per reporting interval. gap_ms excludes open and intentional pauses. poll_us includes framing, read_us measures payload reads. raw estimates client bytes left at the poll. idle_ms counts time since body or framing progress outside holds. [HTTP CAUSE] snapshots raw bytes, TCP and Wi-Fi indications and parser phase at recovery. TCP connected alone cannot establish forward progress.
- Validate exact payload and positioned cues, delayed CR/LF, extensions, trailers, malformed data, overflow and reconnect before firmware build. On Core2 compare SG and GTA on both outputs, artwork on/off, station changes, recovery, stack minimum, heap, watchdog and audio counters against .44. Keep Wi-Fi modem sleep, BLE policy, coexistence, SDK, priorities, stacks, buffers, TCP window, all deadlines, STARTED gate, DSP, SD cache and metadata unchanged. No server changes. Investigate station-switch short writes and slow SD operations separately.

## 03.1.46 Bluetooth PCM pacing experiment

- Roll back to .45 at 826cf2a0cc49d13dbc90eaf5b55adf029426f5d1. Keep its full recovery ZIP and matching ELF. Build once on the isolated test branch with the same verified .43 SDK artifact. No server changes.
- .45 reported occasional 512–1536 byte shortages with 85–105 KiB AAC buffered and no Bluetooth losses, short writes or network recovery. Bluedroid batches reads. A full ring holds about 87 ms at 44.1 kHz stereo. The decoder can publish PCM throughout a long call. Its total duration alone cannot identify a production gap. Synchronous five-second serial reports and the default one-tick delay per 512-byte write are possible contributors.
- Only change Bluetooth TX cfg.delay_ms to zero. Arduino delay(0) requests a reschedule without blocking for a tick. Retain the 5 ms full-ring poll, 1000 ms timeout, loopTask delay, nonblocking silence-padded callback, STARTED gate and shared PSRAM ring (15361 bytes reported, 15360 usable). No resizing, priority, core, SDK, watchdog, Wi-Fi sleep, HTTP, speaker, metadata, SD, artwork or UI changes.
- The existing BT STAT line adds pace=gap_ms/write_us/nonout_us/log_ms/age_ms/log_hits. First three are interval maxima between successful writes, inside one write and in one decoder call excluding timed output. The gap spans reporting but excludes observed intentional pauses, empty AAC, session boundaries and media generation changes. log_ms is previous Bluetooth report wall time, including formatting and waiting for UART space. age_ms is maximum age of the last tracked write at a short read (zero also means no valid timestamp). log_hits counts short reads sampled during reporting. Snapshot before printing, no logging or allocation inside the callback.
- Compare .45 and .46 for at least 60 minutes each with the same station, Bluetooth receiver, artwork and SD card. Count underruns and missing bytes per hour of steady, buffered playback separately from recovery or switching. Check for repeated timeouts, audio loss, watchdog resets, deteriorating heap or stack margins and HTTP recovery. Verify cold boots, reconnect, station changes, speaker switching both ways, SG cue timing, GTA, artwork, volume and spectrum. Do not infer watchdog safety from a successful compile.

## 03.1.47 experimental deferred UART reports

- Exact rollback is .46 at bef43040a0024cd1200e754294b58659a443ec2d, run 49003856162. Keep its recovery ZIP and ELF. Download its verified PSRAM-first SDK artifact with the unchanged library hash and linked checks. One experimental Actions run only, no local build or server changes.
- The .46 shortage had an 85 ms write age, 86 ms peak gap and 53 ms previous report. These peaks do not establish causality. Bluetooth reads in bursts. Keep 15361 PCM bytes, 384 AAC input bytes, delay_ms=0, 5 ms polls, 1000 ms timeout, cooperative scheduling, modem sleep and all .46 playback restrictions.
- Snapshot once in loopTask. Use a single 2048-byte PSRAM slot. While busy, extend the next interval. Only the existing display worker submits periodic lines under the Arduino UART lock, at most one per loop grant. FIFO space is advisory. Never put periodic UART waits in the producer or log or allocate inside the Bluetooth callback. Other event logs are unchanged.
- pace gap and age now use successful writeArray return before yield. log_ms and log_hits cover snapshot formatting only. REPORT describes the previous snapshot and its final UART submission, not physical wire idle. Check span_ms, start/end PCM fill, fmt_us, worker send_max_us and errors. PACE polls is the peak per write. post_ms is first eligible publication after completion. short_at, fill and since_end_ms describe the last shortage. Match refill_at to short_at for time until next observed publication (wait_ms), possibly in the next interval. Zero event timestamp or -1 duration means unavailable. Age is still an interval maximum.
- Run host regression tests in Actions before firmware compilation. Compare sustained SG and GTA playback to .46, interruptions per hour, reporting cadence, competing writers, spectrum smoothness, heap and watchdog behaviour. Verify speaker, switching, recovery and artwork. Do not infer stability or enlarge buffers from one capture.

## 03.1.48 artwork state preservation

- Immediate rollback is .47 at b078431b4e83e6effca09f5e477de25b89c7bebd, run 49009427730. Keep the matching recovery ZIP and ELF. Reuse that run's exact verified .43 PSRAM-first SDK artifact and linked checks. One experimental Actions build, no local compilation, merge or server changes.
- Confirmed in .46 and .47: hidden Now Playing called cancel(false), clearing active and shown while PSRAM pixels remained. Re-entry required another matching UDP offer even for an SD hit and could exhaust the unchanged per-song socket budget. Output switching passed through the same Setup path.
- Hide closes pending transfers and cache handles. Continue checking station generation and playback-selected title and artist while hidden. A matching decoded canvas bound to the accepted ID is eligible for the first normal page paint. Otherwise prefer verified PSRAM JPEG, then retained-ID SD lookup, then a fresh matching UDP offer. Never bind partially decoded pixels. AWM1 text carries no ID. Do not poll for ID-only changes after closing the artwork socket.
- Keep the heap cutoff, socket budget, playback gates, cache validation and deferred writes. Keep all .47 audio, scheduling, reporting and SDK restrictions. Test repeated Setup and Radio visits, both output switches, hidden song and station changes, non-song cues, interrupted transfers and artwork Off. Expect [ART RESTORE] source=psram with no extra socket opens, SD reads or JPEG decodes for a retained canvas. Check spectrum, volume and sustained playback on both outputs.

## 03.1.49 Setup status pages

- Rollback .48 at 02d4297d90fa8738c035df4151cb16e3211bcd6e. Reuse its exact SDK from Actions run 49059787232. Push to test/audiotools-aac-03149-setup-status only after approval for the single Actions run. No local build or server changes.
- Display task only. A/C selects entries or cycles status pages, B opens or returns to Setup, hold B exits. Keep the independent link/output rows. Use only verified peer names for the active MAC. No discovery, remote queries or Wi-Fi scans. No A2DP Sink configuration, PCM format or configured device prefix as negotiated values. Use N/A for unavailable readings.
- Test battery and USB on both Core2 PMIC variants where available, Wi-Fi reconnect, speaker-first boot, Bluetooth reconnect, switching both ways, both backgrounds and hidden-page artwork restoration. Check update cadence, stack, heap, spectrum, PCM and watchdog with .48 controls.

## 03.1.50 Deterministic speaker mixer affinity experiment

- Exact rollback is .49 at cf19c09999e2ff07f0c70651b736a37fa1cdc894, Actions run 49062716175. Reuse that run's verified PSRAM-first Bluetooth SDK. Experiment only on test/audiotools-aac-03150-speaker-affinity. No local compilation or server changes.
- Confirmed mechanism. M5Unified fb20bf98cf73416bf15e004cd4b2237972900f7d defaults task_pinned_core to ~0. Speaker_Class.inl lines 1147–1163 create an unpinned spk_task by default on dual-core ESP32. Mixer clock setup uses floating point at lines 451–454. IDF 4.4.7 components/freertos/port/xtensa/xtensa_vectors.S lines 912–921 can pin a floating-point task to the core of first use. Ending and starting the speaker creates a fresh mixer.
- Unconfirmed cause. After some .49 switches, consumption fell from 6145 to 5214–5509 B/s with the same 44100 Hz input, queue 2/2 and zero reported underruns. No failing capture established mixer placement, DMA starvation or clock error. The only playback change is task_pinned_core = 1. Preserve feeder and mixer priorities, stacks, DMA, gains, conversion, buffers, DSP, Bluetooth, HTTP, modem sleep, artwork, metadata and Setup status.
- Compare speaker-first startup and at least 20 Bluetooth to speaker round trips on SG and GTA, including station changes and status pages. Check speed and distortion, AAC consumption, queue, drops, stack minima and report errors. In deferred [SPK MIX], expect cpu=1 after first release, stack_f/m in bytes (feeder/mixer), and roughly 431 releases per 5000 ms at 44100 Hz with 512 input frames per block. Compare max_gap_us across complete windows. CPU and mixer stack are -1 before first release. Counts restart at mixer initialization. Releases measure source consumption, not DAC playback.
- [SPK I2S] reads the live clock fields after first release. Compare out_cfg_hz with div_hz inferred from the original ESP32 160 MHz PLL and two slots (0 if unavailable). This does not measure the physical word clock. Keep diagnostics out of the audio path except for constant-time release accounting. Host tests model lifecycle transitions. Actual placement, clock behavior and stability require Core2 testing.

## 03.1.53 Core2 touch diagnostics experiment

- Baseline and rollback .52 f48a6829db998aa7b3413f42463792d0a07180d5, SDK from Actions run 49072151970. One experimental Actions build only after approval. No local compilation or server changes.
- M5Unified can retain B while adding C. Simultaneous clicks select C ahead of B in .52. The actual trigger on this Core2 remains unknown. Preserve raw zones, calibration, debounce, ownership, polling cadence, dispatch order, hold timing and repeat behavior. Observe only cached data from the existing M5.update().
- [TOUCH] covers first active poll through first poll without a live contact. t is start uptime, ms is elapsed, n counts active samples, dt is minimum/maximum poll gap including release, all times in ms. id and xy follow first and last live samples, preferring the original ID. ids is the hexadecimal union of contact ID bits. peak counts simultaneous distinct IDs. x and y ranges cover all active IDs. A zero-contact gap splits records.
- down is the initial pressed set, seen the union, click/hold/up the respective event unions. act lists the actual dispatch choices, collapses consecutive repeats and marks truncation with ~. A dash means none. drop counts summaries lost since the preceding publication. The four-entry queue never waits. Use the idle deferred report slot and preserve periodic pacing measurements.
- Compare centre and edge taps, holds, strip exits, rapid taps, Setup navigation and volume repeats while streaming on both outputs. Check peak, x extrema and simultaneous clicks before considering zone changes. Monitor PCM, UART, heap and playback against .52.

## 03.1.54 Core2 touch mapping correction

- Exact .53 rollback is 6e833b65af8315c47be0846eb5a6620d47b6a40f. Use the verified PSRAM-first Bluetooth SDK from Actions run 49074871905. No local compilation or SDK rebuild. Keep the workflow activation separate until approval. Provide the standalone firmware.bin at 0x10000 and verify it against the application in the full image.
- Measured raw X on this Core2 was 10–22 for A, 162–186 for B and 298–308 for C. Physical B holds also started at 216 and 222. Both mapped to C under the original 214 threshold and increased volume. These observations support a device-specific raw mapping. They do not establish the cause of touch displacement.
- Use the cached M5Unified touch strip at Y 240–279. Assign A at X 0–94, B at 95–239 and C at 240–319 on a single initial contact. Keep that ID and key across horizontal drift. Owner lift or strip exit releases the key. Require all contacts up before rearming. Screen-origin gestures and ambiguous simultaneous starts cannot acquire a button.
- Radio, Now Playing, Setup, deferred saves and volume use the same mapped keys. Preserve M5Unified button timing, 20 ms minimum poll spacing and 500/200 ms volume hold/repeat. Keep the .53 deferred trace. Coordinates and IDs remain raw, button fields describe the calibrated keys. No dependency patch, extra touch polling or display calibration.
- Verify centre and edge taps, B holds, horizontal drift, strip exit/re-entry, multiple contacts, Setup navigation and volume on hardware. Compare playback, touch traces and speaker timing against .53.

## 03.1.55 Wi-Fi Network Manager experiment

- Physical A/B/C mapping passed on .54. Roll back to test/audiotools-aac-03154-touch-mapping at 9064b98bf8ba6e89b48da95e1b4bd5860ec5e6bd. Upgrade or downgrade with standalone firmware.bin at 0x10000 without erasing flash. The merged recovery BIN includes 0xff over the 20 KiB NVS region and can erase preferences.
- Keep the workflow inactive until explicit source review and build approval. Use the verified Bluetooth artifact from run 49078387026 and the existing hash and linked allocator checks. Retain all 15 checks plus wifi_manager, wifi_profiles, wifi_scan, wifi_ui and wifi_probe (20 suites). No local compilation, SDK rebuild, framework changes, server changes or merge.
- Use Wi-Fi station mode, modem sleep, nonpersistent driver configuration and a single application retry policy. Arduino 2.0.17 WiFiGeneric.cpp unconditionally calls WiFiScanClass::_scanDone before user callbacks and retries the first failed association through the no-argument WiFiSTAClass::begin. The .54 ELF/map verified external references to both. Application link wrappers remove only those implicit calls. Verify scripts/check_wifi.py before compilation and with linked afterward. Stop on drift. Never add another scanner, WiFiMulti, WiFi.reconnect or no-argument WiFi.begin.
- Scan only on request, one passive country-permitted channel at a time. loopTask exclusively retrieves or clears the driver list. Arduino event handlers publish counters only. Do not overlap scans, including stopped scans awaiting completion. PSRAM holds 32 raw records and up to 24 display entries. This does not cap driver allocations. Admission requires 24 KiB free internal and a 12 KiB largest block. Abort under 16/8 KiB pressure. Historical minimum is diagnostic only for scanning. Preserve the independent existing artwork cutoff.
- Require HTTP and display release acknowledgements plus the decoder boundary before changing the link. Keep the existing 10 second Wi-Fi retry cooldown and HTTP thresholds, output ownership, A2DP gate and speaker core. Intentional Wi-Fi operations defer the Bluetooth recovery reboot and give a disconnected receiver a fresh interval on exit. Never weaken the watchdog. Check radio reachability independently of GOT_IP. The fixed LAN catalogue endpoint must return a complete station array with length or close framing within 192 KiB including headers. Validate it for both bootstrap and resume.
- After a cancelled scan require DONE or successful driver stop followed by an IDF and Arduino queue marker, then successful list cleanup. Keep a visible Retry on failure. Never authorize a join or rescan by elapsed time alone. Check the pinned postArduinoEvent entry point, both wrapper callers and the final linked ELF.
- Resume failed local initialization at its first incomplete stage. Check worker acknowledgements before the decoder boundary. On exit after failed verification, park playback and retire the ticket before background recovery. Give Bluetooth a fresh recovery interval on intentional exit.
- Treat inaccessible profile namespaces and uncertain generation reads as storage failures. Test interrupted deletion, durable writes followed by readback failure, cleanup retry, and the final private touch release.
- The awc-wifi namespace holds two versioned blobs. Never log credentials, key positions or private touch samples. Do not upload NVS or device dumps. The existing partition configuration does not guarantee encrypted credential storage. Legacy awc-radio keys stay available to .54 unless explicitly forgotten. Forgetting is logical removal, not physical flash sanitization.
- Test offline cold boot, empty/full/failed NVS, legacy migration, power cycling and interrupted writes. Exercise wrong passwords and restore, open and secured APs, same-name networks of different security, profile disable, fallback, forget active and server unavailable. Cancel during scan, association, DHCP and restore. Run 30 scans with A2DP connected and 20 AP changes. Check transient and settled internal heap, largest block, PSRAM, task margins, callback losses, no progressive leaks, no stale sessions, no reboots. Verify both themes and no password diagnostics. Repeat SG and GTA, artwork, cache, Bluetooth, speaker and output switching with 60 minutes per output. Separate intentional pauses from normal playback.


## WG.02 isolation
Hardware-verified WG.01 tag 3600668cbcd53d989a622fcc00c7614e4ed77e15
passed repeated connectivity and power-cycle tests. Preserve the WG.01 binary,
USB script and wg01/peer layout. This branch integrates its pinned protocol core
on .56 f2909eed8c10b1cf62a3730ff246c5fcd7607ae1, speaker only.
No Classic BT startup, TLS experiment, UDP metadata, album transfers, default
tunnel route or changes to server. Keep Wi-Fi modem sleep enabled. Do not log
credentials. Use A/C to select WireGuard and B to apply. Show the on/off preference
beside the name and keep the live tunnel status right-aligned.
See wg02/README.md for hardware acceptance. CI success does not certify streaming.

## WG.02 corrective build on test/wireguard-psram

Preserve the GUI from 9b1de9c and the original WG.02 binary b7fa625.
Remote GTA alone uses 102400 bytes for startup and recovery. Keep the
262144-byte ring and 32768-byte LAN/public target. One direct LAN measurement
on Emotion 98.3 reached these targets in 6.43 s and 2.20 s respectively.
Repeat on hotspot before drawing conclusions about WAN delivery.

AudioTools substitutes 401 on a header timeout and Arduino WiFiClient flush
can consume early input. Keep WG-only request state distinct from LAN and
public redirects. Require a live epoch, authenticated link and verified
socket addresses. Retire the /32 on tcpip_thread. The old output callback
counted revoked TCP requests as drops. Confirm the actual mix using the FIN
subset and observe RX lifetime, queue pressure, HTTP termination reason and
free heap across cycles. Never mark physical acceptance from CI.

## WG.03 metadata and artwork experiment

WG.02 rollback tag efc0b92bd1b083247acf02f461e559fce547727d, Actions run
49495772018. Keep WG.01, .56 and the separate TLS branch intact. The prior
UDP isolation applies to WG.02. WG.03 permits only the home UDP 8089 service
alongside WG.02 TCP. Keep public audio direct even when private data needs
WireGuard. One connected socket owns the subscription and paced credits.
Retain the .56 cache format, pressure gates, station identity and UI. Native
ICY uses the same audio byte and PCM positions. No TLS or Bluetooth startup.
The .02 ELF shows View 18456 and framebuffer 153604 bytes. Verify allocation
timing against device logs before diagnosing the 172092-byte PSRAM step.
See wg03/README.md for acceptance and limitations. No WG.04 before approval.

## WG.03.1 Singapore artwork

WG.03 rollback tag WG.03 points to 6c2fd82addd386c4aa8a247a9adf4e279f989bc2,
run 49508234358. Keep its 0x10000 application and NVS intact.
Compared with .56 the direct public audio path no longer primes the server's
Singapore proxy snapshot. Direct ICY carried text, while AWQ2 returned
a station fallback without an ID. A temporary proxy listener produced a
matching ID on LOVE 972. No ID means no SD lookup or chunk request yet.
Keep the WG.03 audio reserve gates and public routing unchanged.

Pair this build with server test/wg03-1-singapore-artwork at
8cdd25dbb368453d551e00155205efa40c23d3d1. Use only the already audible
Singapore text pair with artwork enabled, never the next ICY marker.
Use the existing socket and subscription token. Renew on a cue change,
reject stale IDs and credits, preserve the existing AWM2/AWR1/AWA1 path,
GTA schedules, logo fallback and SD format. Keep Bluetooth disabled.
Check LAN and hotspot cache hit/miss, stale packets, pressure and steady
speaker, heap and tunnel counters on hardware. See wg03/README.md.

## WG.04 Bluetooth integration

The WG.03.1 tag preserves 61925058ce2fd70f4c898b6038f42f4483246ee6
and run 49556451263. Keep companion server 8cdd25dbb368453d551e00155205efa40c23d3d1.
Only this experiment supersedes speaker-only startup restrictions. Retain
speaker-first boot, direct public audio, the WG.03.1 token-scoped artwork
extension, the existing WG routing, buffers, recovery, SDK and modem sleep.
Do not restore .56's fixed receiver name or reboot on receiver loss.

One manager owns inquiry, outbound connection and NVS awc-bt/devices.
The pinned library's automatic inquiry and heartbeat reconnect paths must
stay suppressed. Keep its media pump, nonblocking TX callback, shared PCM
lease and generation gate. Do not release BLE or deinitialize the controller.
The one-shot startup worker checks default controller initialization before
Arduino's unbounded idle wait. Existing stack sizes and priorities are retained.
Never reallocate the speaker's live ring in AudioTools begin. Pair and
forget by address only. Do not connect before GAP reports inquiry stopped.
Use the existing PSRAM-first libbt.a from run 49147115518, without rebuilding.
Check memory, timing, both routes and devices per wg04/README.md.
WG.03.1 device reference was 145–150 KB free internal, largest block 110580,
HTTP/WG/UI margins 1272/4496/1384 bytes. These are not WG.04 results.
Hardware stability requires physical validation. No WG.05 or server changes.

## WG.04.1 reliability experiment

Rollback tag WG.04 at e1e9616cb86e646427293b648e234b8e319b06f3,
Actions 49567713136. Preserve WG.03.1 and the companion server.
The IDF page timer is 5120 ms. Only classify a page timeout on GAP HCI 4.
Do not infer it from elapsed time, alter coexistence or extend the 22 s timer.
Keep a single owner, speaker until STARTED, no retries before disconnect,
and no repeated controller startup. Delay optional artwork during negotiation.
Retain all audio, RSSI, historical heap, credit and tunnel pressure gates.
Only a due credit needs an idle tunnel. Queue pressure alone does not erase
the independent four-sample memory history.
A Bluetooth refill never flushes PCM or bypasses a session boundary.
Keep ordinary 500 ms dead and 5 s idle handling. Allow one owner-checked
renewal per prolonged refill episode. See wg041/README.md for rearming,
task residency sampling, diagnostic limits and physical acceptance.
Use only the pinned .56 PSRAM-first SDK. Keep tick code IRAM-safe and
do not put task samples or hook state in PSRAM. One Actions build only.

## WG.04.2 Bluetooth paging experiment

WG.04.1 rollback tag points to 2dd993aa999c1c01e9142f8c99699d71317a9b8f,
run 49658712962. VAPPEBY and Mi True Wireless Earphones both experienced
confirmed ACL HCI 4 at 5127–5133 ms. Radio contention remains a hypothesis.
Keep the 5120 ms controller setting, modem sleep, normal RF policy, pump,
rekeying, STARTED handoff and WG.04.1 retry limits. Never stop speaker
playback to meet the soft 160 KiB goal. Pause only eligible HTTP reads
for the current station and session, with the 24 KiB floor. Release on
ACL result, cancellation, failure or deadline. Do not count quiet time
as HTTP idleness. Compare PAGE NET against AP counters before inferring
airtime. Run all prior checks plus wg042/tests before one Actions build.

## WG.04.3 controller and reconnection experiment

- Rollback WG.04.2 at 237b0ab09ff18dfd68dafcf4c59eb8017b83bc4f,
  Actions 49664967838. Preserve its application, symbols and NVS.
- Both .56 and WG.04.2 can fail on reconnect. .56 reproduced with HTTP
  stopped and 45–48 KB free. WG.04.2 recorded HCI 4 near 5.13 s.
  IDF 4.4.7 bta_dm_cfg.c defines 8192 slots. No confirmed RF cause.
- Keep modem sleep enabled even after controller startup. Do not repeat
  .29 or use private HCI writes or deprecated coexistence overrides.
  Keep actual GAP status separate from release of the network window.
- Saved peers retry after 3, 6, then 9 s plus 0–999 ms jitter on page
  failures. Keep manual paging bounded. Require media STARTED before
  speaker handoff. Never clear bonds on transient peer-down status.
- Run inherited suites and wg043/tests before the single Actions build.
  See wg043/README.md for both receivers, 10 consecutive reconnects per
  route and receiver, power cycling and hour-long GTA sessions per route.
  No hardware pass may be inferred from CI.

## Permanent Setup menu requirement from WG.04.4 onward

All future firmware builds must keep Firmware version as the final selectable,
read-only Setup row, never a footer or detail page. Use the same authoritative
setupUi::firmwareVersion in SetupModel.h for the serial banner and the row.
Keep A/C navigation, inert B, both palettes, existing typography and row size.
Add future rows before Version. Keep the navigation and banner identity tests.

## WG.04.4 experimental safeguards

WG.04.3 rollback tag ec8b38390651c93c0c9ca1d93adc9764304c5b8a,
run 49755646823. HCI 4 persisted on both peers and routes. No proof that
Wi-Fi, CPU, heap or the peer alone caused the missed pages. Keep the
controller settings, modem sleep and built-in coexistence policy. Do not
use private HCI writes or deprecated preference overrides. Wait for the
matching ACL teardown when observed, keep automatic retries bounded,
and never hand off before STARTED.

Use recent AAC consumption and actual replenishment to admit HTTP pauses.
Preserve the 256 KiB ring and normal 32/100 KiB targets. USB LAN100 is a
single-use experiment for the next direct GTA station change only. Keep
the .56 PSRAM-first SDK, pinning and stacks. Measure CPU, low water,
underruns and stack minima on the Core2 before claiming improvement.
Check wg044/README.md and run all inherited and wg044 tests in Actions.

## WG.04.5 paging and refill experiment

Rollback WG.04.4 at 8f76cb97c7a9e96b022e21c97cbcc1d075d905d6,
Actions 49837672266. Preserve the application, NVS, SD and .56 SDK.
The final read-only Firmware version row and boot banner must match.

WG.04.4 could veto all future pauses after a missed pre-page peak.
Keep the eight-second pending limit distinct from actual restoration.
Require recent delivery and measured reserve on the first and subsequent
dials. Retain a shortfall charge across incomplete refills. Stop HTTP
withholding on release or reserve pressure without closing the stream.
Retain WG044 aliases for WG045 LAN100 and LAN32. LAN100 remains one-shot.
Do not change modem sleep, HCI, RF preferences, cores, stacks, decoder,
prefill defaults or the ACL teardown fence to chase HCI 4. Keep speaker
output until media STARTED. Only explicit HCI 0x15 confirms the peer
reported power-off. Count cancellations separately.
Run all inherited suites and wg045/tests. Follow wg045/README.md on
both receivers before claiming hardware reliability or heap improvement.

## WG.04.6 experimental paging and TCP observations

Rollback is tag WG.04.5, commit f2abb140ccb7ae02eb45865420aeaaa603161e50,
run 49848932049. Retain the WG.04.5 application at 0x10000, SD and NVS.
Reuse the existing .56 Bluetooth SDK from 49147115518. Keep the server,
controller, modem sleep, scheduling, decoder, routing and prefill unchanged.

WG.04.5 could submit the page before HTTP observed the hold. A retry
could also land 751 ms before the pending refill veto expired. Neither
observation proves a radio cause for HCI 4. Require a current HTTP
acknowledgement before a quiet dial. Charge preparation to the original
budget, use the 300 ms minimum safety allowance and retain the live
fallback. Wait at most 1200 ms from the original retry deadline only
when pending refill alone vetoes a safe quiet dial. Continue receiving
during that wait. Keep the original attempt limits and ACL guards.
Do not infer TCP window behaviour from application delivery alone.
Run inherited suites plus wg046/tests. Use wg046/README.md to compare
manual and automatic first tries, retries, cancellations, sequence times,
post-release delivery, stack margins and both audio outputs on hardware.
Keep the read-only version row and boot banner in sync.

## WG.04.7 car pairing experiment

Rollback tag WG.04.6 points to 8a5f089c2429121941a884fe564e57783666cb6d,
run 49956783528. Keep SD, NVS, the WG.04.6 quiet paging grant and ACL
fence, output gain, buffers and the already verified .56 Bluetooth SDK.
The pre-change source did not enable DisplayYesNo. Its library silently
accepted numeric requests and supplied a fixed PIN. This does not prove
which stage failed on MG BT_EFBF. Verify in the parked car.

Require explicit consent for new pairings. Only the active peer and
attempt may authorize a response. Never log pairing digits or touch
positions. Bluedroid owns link keys. The application owns awc-bt/devices.
Do not reset either to troubleshoot the car. IDF 4.4.7 handles Just Works
before the public GAP callback. The application wraps BTA_DmConfirm to
gate that path and observes the original A2D_FindService completion.
Reaudit the ABI, threading and callers if the pinned SDK changes. Never
start an extra SDP search in the paging window. Keep the firmware row last.
The display worker owns the bounded SD log. Run all inherited tests
and wg047/tests. See wg047/README.md for hardware checks.

## WG.04.8 MG car bonding and connection trace

WG.04.7 rollback 1b78cc7000996246acb9d4d5454e5b60c838aaf2, run 50085626344.
Keep WG.04.6 too. MG attempt 67 reached ACL and Sink SDP. The reason 0
in btc_av.c is synthetic on open failure. Previous attempts could supply
the Last drop value. Neither proves the peer refused authentication.
Preserve normal Connect, quiet paging, explicit pairing consent, Bluetooth
SDK and all existing audio and network settings. Pair only (car) uses
BTA_DmBondByTransport for Classic only and requires a confirmed absent
bond. Never remove or overwrite keys as an automatic recovery. Verify the
local key after GAP authentication before remembering the device.
Version-specific trace hooks consume event codes only. Audit libbt.a, the
IDF structures, callback ABI and symbol call sites before a toolchain change.
Never persist the live trace or capture credentials, digits or packet data.
Keep the 100-byte SD summary compatible. Run wg048/tests plus inherited
checks before firmware compilation. No merge until MG pairing and audio
are physically verified. See wg048/README.md.

## WG.04.9 station carousel experiment

Use WG.04.8 fb74ae0500f5335912aeb67a1369dedd892b2d2e for rollback.
Keep this change on test/station-carousel until hardware approval. The
decoder loop owns the pending selection and its wrap-safe deadline. Never
open a stream or write NVS during browsing. Short B hides the preview and
keeps the deadline. Preserve other pages and existing hold handling.
Only awc-logo may decode SD PNGs and drive the display. Do not allocate,
read SD or decode in an animation frame. Keep the 1.5 MiB allocation
reserve, pressure gates and thumbnail cap. Run all inherited checks plus
wg049/tests before the single Actions firmware compile with the existing
.56 SDK. See wg049/README.md for hardware tests, including MG acceptance.

## WG.04.10 carousel profiling

Keep WG.04.9 128e8a8a546850f624b9b36167ec3678436d4738 and WG.04.8 for
rollback. WG.04.9 measured 2–6 FPS and 111–173 ms average frame time.
Do not infer the cause of the 3077 ms polling gap or the three short writes
from overlapping aggregates. Collect the phase breakdown in wg0410/README.md.
Only awc-logo can use the shared PSRAM PNG/strip workspace. Fence all LCD
reads before reuse. Keep a single active palette generation, the 1.5 MiB
reserve, and the existing audio gates. Run both carousel host modes and all
inherited tests before the single normal Actions build on test/station-carousel.
No stable merge before physical approval.
