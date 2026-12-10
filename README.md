# AWC-Radio-M5Stack
AWC Radio Bluetooth car player for M5Stack Core2

To build the experimental Now Playing firmware locally, install PlatformIO and
Pillow, run `python scripts/inter_fonts.py` to generate the Inter font assets,
then run `pio run`.

## 03.1.22 UDP metadata experiment

Use the companion server branch `feature/core2-udp-metadata` with UDP port
8089 reachable on the LAN. This firmware enables UDP metadata with
`AWC_UDP_METADATA=1` and uses that transport exclusively. Setting the flag
to `0` restores the 03.1.20 HTTP metadata client. Audio still uses TCP 8088.
The Core2 keeps its station subscription active across both display pages and
caches the latest title and artist in PSRAM. The server pushes changes and
refreshes the current text every three seconds. `[NOW UDP]` reports
delivery, sequence gaps, rejected packets, socket errors, and internal heap.
Compare it with the existing `[PCM]` diagnostics during hardware testing.

## 03.1.1 Core2 bench test

Use a FAT-formatted microSD card. With the radio server available, tune to a
station and look for `hit=0 decoded=1 saved=1` in the 115200-baud serial log.
The square logo should fill the screen height, with 40 black pixels on each
side. Switch away and back, then reboot and confirm the log reports `hit=1`.
Try an uncached station with the logo endpoint unavailable, and boot once with
no card. Both cases should show the station name.

While streaming to the paired speaker, switch stations rapidly and hold the
volume buttons. Check automatic speaker reconnection and stream recovery.
Compare the `[LOGO]` SD, HTTP and LCD timings and internal heap against the
existing audio and network counters, and listen for dropouts during cache
misses and hits. The CI symbols artifact includes the linker map and ELF.

### Bluetooth recovery

1. Flash the 03.1.1 test build without erasing flash or NVS. Open the serial
   monitor at 115200 baud. Confirm the 03.1.1 banner, saved Wi-Fi and playback
   on the paired speaker.
2. Turn off the speaker and wait for the disconnect log. Turn it back on early
   enough for it to reconnect within 60 seconds. Confirm playback resumes
   without a reboot. Repeat, with the two outages together exceeding 60 seconds
   and each outage under 60 seconds.
3. After playback resumes, leave the speaker off. Expect one
   `[BT RECOVERY] Disconnected for 60 seconds; rebooting` message and a fresh
   boot banner. Keep the speaker off for another two minutes and check that
   the Core2 does not reboot again.
4. Turn on the speaker. Confirm Wi-Fi, Bluetooth and playback recover with the
   saved settings. Repeat the long-outage test after reconnecting and check
   for the same single reboot with no panic. Verify a previously cached logo
   still reports a cache hit.
