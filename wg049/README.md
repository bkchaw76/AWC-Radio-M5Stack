# WG.04.9 station carousel experiment

Branch test/station-carousel starts at WG.04.8 commit
fb74ae0500f5335912aeb67a1369dedd892b2d2e, Actions run 50265055575.
The previous build was verified in CI. No MG acceptance log or live heap
capture for that build was available in this workspace.

## Flash and rollback

Use the existing WG.04.8 Core2 partition layout. In ESPConnect stop the
monitor, choose firmware.bin at 0x10000 and leave full chip erase OFF.
Flash only the application, then use physical reset. Check the final
Setup version row. Do not write the application to 0x0000. Keep NVS,
the card, receiver pairings, Wi-Fi and WireGuard configuration intact.
To roll back, flash the WG.04.8 application at the same offset. Its SHA-256
is 6818813d6b66fdcb397a1f0f0f88732fe7c23d9be43943b94159737d56a471ec.

## Controls and design

A/C on the logo page browse without touching the stream. The last click
starts a fresh three-second deadline. B hides the preview and opens Now
Playing without changing the deadline. A/C there still switch immediately.
Entering Setup or Wi-Fi management cancels a pending preview. Existing
long holds remain volume down/up and Setup. The existing station save
still requires five seconds of successful playback and PCM delivery.

The preview background is black. The normal Radio page still follows
the existing display theme, including its original black in Dark mode.
Only the display task accesses SD and SPI. Cached PNGs keep the original
/station-logos path and hash. No preview network fetches occur. An absent
or unreadable file uses its station name. Cold entries may initially show
names until a safe idle decode. Leave the original SD card mounted. The
catalogue is fixed for the boot. The cache is rebuilt on restart and
theme change. A settled selection checks file time and size. Restart
after externally replacing files with identical timestamps and sizes.

A single 320 by 32 strip is composed in PSRAM, then sent through M5GFX
using clipped sprite transfers and waitDMA. No direct PSRAM DMA is assumed.
The motion target is 33 ms, with reduced cadence under pressure. Optional
thumbnail slots are capped at 48 and limited by measured free PSRAM and
largest block. Allocation leaves 1.5 MiB of PSRAM at that point. The
initial 240 px station canvas remains in use. Up to two further canvases
are rotated into service. A 96 KiB compressed PNG buffer is reused.
No 72 px cache, extra task, or full-screen back buffer was added.

## Physical acceptance checklist — all items pending

- [ ] Record free internal RAM, largest block, PSRAM, task margins and
      underruns on WG.04.8 for the same route, station, output and card.
- [ ] Check boot restoration and original centred 240 px logo, theme,
      Setup version, hold A/C volume, hold B Setup, no tap on release.
- [ ] Wait for LOGO CACHE to settle. Cycle every station both ways,
      including both wrap points. Check 72/120/72 px layout, clean edges,
      dim sides, centre colour, entry, reversal and final enlargement.
- [ ] Tap rapidly for five minutes. Check that each tap resets the timer,
      old audio continues, and only one switch occurs three seconds after
      the final tap. Return to the active station and confirm no reopen.
- [ ] Press B during travel. Verify immediate Now Playing for the old song
      and delayed commit using the original timer. Test A/C on Now Playing,
      Setup cancellation, stopped playback and saved selection after reboot.
- [ ] Test a spare SD card with one missing or invalid logo. Confirm
      station-name fallback and no logo HTTP requests from browsing.
- [ ] Check Singapore and GTA separately on speaker and Bluetooth. Verify
      metadata timing, artwork, volume, spectrum and unchanged sound.
- [ ] While parked, verify MG pairing, sound and reconnect after independent
      restarts of the Core2 and car. Repeat with the other saved receivers.
- [ ] Test GTA through WireGuard with Bluetooth, including rekeying, and
      public radio with the tunnel enabled and disabled. Test Wi-Fi loss,
      network switching, HTTP recovery and speaker fallback.
- [ ] Play for 60 minutes or more. Compare UI PERF, CAROUSEL, LOGO CACHE,
      PCM, SPEAKER, NET, BT and WG queue reports. Check for audible gaps,
      new steady underruns, resets, progressive heap loss and allocation errors.

UI PERF uses observed frame start intervals during motion and includes LCD
and yield time in render cost. Skipped frames are estimated against 33 ms.
The cache load time is cumulative active work. Frame rate and stability
require actual hardware measurements. Do not merge without physical sign-off.
