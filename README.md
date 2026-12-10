# AWC-Radio-M5Stack
AWC Radio Bluetooth car player for M5Stack Core2

## Stable firmware 03.1.1

This is the preferred M5Stack Core2 baseline, based on the device-tested 03.1
station-logo microSD cache at `96a66803a80341fce7e6cce83ab72b99eb801f45`.
The 03.1.1 firmware changes only the startup banner. The original bench test
confirmed cache hits after reboot and recorded internal RAM as low as 260 bytes.
Extended crash-free operation has yet to be established.

Download the merged 16 MB flash image from the
[stable release](https://github.com/bkchaw76/AWC-Radio-M5Stack/releases/tag/v03.1.1-stable)
and flash it at offset `0x0`. The startup banner at 115200 baud begins with
`AWC Radio 03.1.1 stable`.

## Core2 bench test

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
misses and hits. The CI linker map captures IRAM placement.
