# AWC-Radio-M5Stack
AWC Radio Bluetooth car player for M5Stack Core2

## 03.2 Core2 bench test

Use a FAT-formatted microSD card. Tune to a music station and confirm album art
appears. Tap within the displayed image to switch to the station logo. Tap the
logo to return to automatic artwork. Black margins and the A/B/C controls should
leave the mode alone.

Check that tracks without artwork and non-song segments use the station logo.
Switch stations rapidly and check that an in-flight download from the previous
station never becomes the current image. Confirm rectangular artwork is centered
and fits within 240 by 240 pixels without stretching.

The 115200-baud serial log reports `[ART]` cache hits, saves, fitted dimensions,
request timings, internal heap free and low-water mark, largest free internal
block, PSRAM free, and stack headroom. Tune away and back, then reboot and check
for cache hits for both image types. Boot without a card and check that valid
downloads still display. The station name is the fallback if no image displays.
Compare heap measurements and audio continuity on cache misses and hits while
switching stations, adjusting volume and reconnecting the Bluetooth speaker.

Increment `AWC_FIRMWARE_VERSION` in `src/FirmwareVersion.h` for every new build.
The serial banner and CI artifact name use that value.
