# AWC-Radio-M5Stack
AWC Radio Bluetooth car player for M5Stack Core2

## 03.1.11 artwork on microSD

1. On the radio server's local **Artwork Manager** page, select **Download
   160 × 160 artwork ZIP**. The export contains images already matched and
   cached on the server.
2. Extract the ZIP and copy its entire `artwork` folder to the root of the
   Core2's FAT-formatted microSD card so the JPEGs are under `/artwork/`.
3. Open Now Playing with a short press of **B**. Once song metadata arrives,
   the firmware checks its normal `/album-art/` cache and the exported images
   on the card before considering a download. A preloaded hit logs
   `[ART] cache sd-export-hit` at 115200 baud.

The card avoids a Wi-Fi artwork transfer for songs in the export. The small
song-metadata request still follows its audio and internal-heap checks. If those
checks defer the request, the page keeps its last known display or the station
logo. The existing server export covers its indexed artwork library, so live
Singapore tracks outside that library may still use the station logo.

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
