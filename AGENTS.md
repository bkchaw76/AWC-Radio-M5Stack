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
