# Core2 WG.04.10 · Carousel profiling and Light/Dark themes

Use test/station-carousel. WG.04.9 (128e8a8a546850f624b9b36167ec3678436d4738)
is the direct rollback. WG.04.8 (fb74ae0500f5335912aeb67a1369dedd892b2d2e)
is the equivalent playback control without the carousel.

## Flash or roll back

Stop the serial monitor. In ESPConnect write only firmware.bin at 0x10000
using the existing Core2 partitions, with full erase OFF. Reset physically
and verify the last Setup row. Do the same with either rollback application.
Preserve NVS, bonding, Wi-Fi, the WireGuard profile and existing SD contents.
Never write the application image at 0x0000.

## Design and limits

A/C on Radio preview the previous/next logo. Every click restarts three
seconds. B shows Now Playing and keeps the pending deadline. A/C on Now
Playing still switch immediately. Setup and Wi-Fi management cancel the
preview. Holds and station persistence follow WG.04.9.

In WG.04.9 a 120-row frame used four submissions and three forced sleeps,
a 240-row frame eight submissions and seven sleeps. Each pass cleared an
entire 32-row sprite, including unused rows. That work is confirmed. The
relative cost of preemption, external memory and SPI needs device data.
WG.04.10 reuses the external 96 KiB PNG input area as a 320 x 120 sprite.
The display worker finishes its transfer before any reuse. One navigation
submission, up to two during zoom. Horizontal and vertical bounds cover the
old and new tiles. For scaled rows, read and write contiguous blocks and
do the work in a 480-byte local row. No additional task or DMA buffer.
M5GFX chooses the transfer method. No direct PSRAM DMA is assumed.

Keep a single palette generation of 120-pixel thumbnails and up to two
additional 240-pixel canvases. A complete 72-pixel set would cost 425,088
more bytes for 41 stations and helps only at the endpoints of a slide.
There is no second theme cache. Theme changes forget old slots and reuse
storage. PNGs are recomposed on the selected palette. The centre stays at
full intensity and edges interpolate toward that background. No preview
downloads. Idle cache work waits for healthy playback, and for at least
400 ms of navigation inactivity. Existing SD fallback names are retained.

Normal animation is on. AWC_CAROUSEL_ANIMATION=0 gives a static selector
for a separate controlled comparison if needed. CI exercises both modes
in host tests. Only the normal firmware is built.

## Interpreting the serial capture at 115200

- [UI PERF] reports opening, navigation, closing and static counts.
  FPS uses active intervals only, including initial queue delay. Static
  redisplays do not add browsing time. Skips are relative to a 33 ms goal.
  LCD is elapsed submission time including any blocking inside M5GFX.
  DMA covers the final fence and transaction close. These are wall times,
  not independent hardware bus counters. Compose includes clearing, scaling,
  blending and fallback text. One in 16 transformed rows per tile is sampled.
  Read/write include bulk copy and preemption. Timing itself has overhead.
  Compare stripe_gap_max (us), late_ms and UI ticks with [CPU0] ui and
  busy_pct. Use [CPU1] loop and speaker samples for the playback comparison.
- poll_max_ms identifies the longest input interval since that event report.
  Display mask 1 means paint was observed, 2 means cache work was observed.
  The flags do not prove causation. Confirm, codec reset and normal decode
  times are microseconds. Each out value is the PCM write portion of its
  enclosing operation. Compare [INPUT], [AAC PERF], [PCM], [PACE] and [NET].
  Bluetooth writes poll at 5 ms with a 1,000 ms timeout per 512-byte chunk.
  Three timeouts could explain a 3,077 ms gap. No time-aligned evidence
  currently establishes that explanation. The underlying writer, reader
  pause, decoder reset and task placement also exist in WG.04.8.
- [LOGO CACHE] includes runtime allocation, internal free/largest, PSRAM,
  display stack minimum, cache work time, SD/PNG and file stamp times.
  Reset count and rebuilt stores refer to palette changes. A failed preview
  reports the zero-based catalogue index, name, hashed path and failure.
  A decode failure alone cannot distinguish a damaged image from a library
  limitation. Preserve the card unchanged for diagnosis.
- [CAROUSEL] shows the one-based selection and cumulative confirms/switches,
  and the minimum sampled AAC and PCM fill during the paint window.

## Core2 acceptance checklist

1. Keep the same SD card, receiver, signal conditions, stations and routes.
   Record WG.04.8 and WG.04.10 five-minute steady playback windows and the
   same sequence of confirmed switches. Match switch count, not click rate.
   Compare WG.04.9 for animation speed. Separate cold-cache, warm-cache,
   browse-only, confirmation, and recovery intervals. Save full serial logs.
2. On each theme inspect a transparent Singapore PNG, opaque GTA logo,
   readable missing assets and the normal centred 240-pixel logo. Toggle
   repeatedly in Setup without reboot. Check no stale border or audio gap.
3. Browse the catalogue both ways for five minutes. Reverse rapidly, cross
   both ends, return to active, confirm stopped, open Now Playing with B
   before timeout, and exercise holds. Confirm one change at three seconds
   after the final click. Check that preview alone opens no stream.
4. Test Singapore public and GTA LAN on speaker and Bluetooth. Repeat GTA
   over WireGuard with Bluetooth, including rekey. Check metadata, artwork,
   volume, output changes and MG audio after restarting each end separately.
5. Run at least 60 minutes. Target 20–30 active FPS, no stalls, continuous
   PCM drops, underruns or Bluetooth losses. Check decoder maxima against
   WG.04.8, short writes separately at switches, network recoveries, resets,
   display stack, heap minima and post-warmup memory trend. A power-on reset
   by itself does not establish a watchdog crash. Hardware results pending.
