# AWC-Radio-M5Stack
AWC Radio Bluetooth car player for M5Stack Core2

## 03.2 Core2 bench test

Use a FAT-formatted microSD card. With the radio server available, tune to a
station and look for `hit=0 decoded=1 saved=1` in the 115200-baud serial log.
The log reports original PNG dimensions, for example `source=download png=256x256`
for a download and `source=cache png=256x256` for a cached file. The square logo
should fill the screen height, with 40 black pixels on each
side. Switch away and back, then reboot and confirm the log reports `hit=1`.
Try an uncached station with the logo endpoint unavailable, and boot once with
no card. Both cases should show the station name.

While streaming to the paired speaker, switch stations rapidly and hold the
volume buttons. Check automatic speaker reconnection and stream recovery.
Compare the `[LOGO]` SD, HTTP and LCD timings and internal heap against the
existing audio and network counters, and listen for dropouts during cache
misses and hits. The CI linker map captures IRAM placement.
