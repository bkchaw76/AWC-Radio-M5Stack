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

## 03.1.49 Setup status pages (pending build approval)

- Rollback .48 at 02d4297d90fa8738c035df4151cb16e3211bcd6e. Reuse its exact SDK from Actions run 49059787232. Push to test/audiotools-aac-03149-setup-status only after approval for the single Actions run. No local build or server changes.
- Display task only. A/C selects entries or cycles status pages, B opens or returns to Setup, hold B exits. Keep the independent link/output rows. Use only verified peer names for the active MAC. No discovery, remote queries or Wi-Fi scans. No A2DP Sink configuration, PCM format or configured device prefix as negotiated values. Use N/A for unavailable readings.
- Test battery and USB on both Core2 PMIC variants where available, Wi-Fi reconnect, speaker-first boot, Bluetooth reconnect, switching both ways, both backgrounds and hidden-page artwork restoration. Check update cadence, stack, heap, spectrum, PCM and watchdog with .48 controls.
