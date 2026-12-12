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
