# WG.04.7 Core2 car pairing experiment

Use firmware.bin at **0x10000** with the existing Core2 radio partitions.
Keep NVS and SD. The application ZIP does not contain a bootloader.
Rollback is the application from tag WG.04.6, commit 8a5f089c2429121941a884fe564e57783666cb6d,
[run 49956783528](https://github.com/bkchaw76/AWC-Radio-M5Stack/actions/runs/49956783528).
Its SHA-256 is 99d3d21c9a3ca320c70082d50e4c4efa1eefb9861f8e2b3333015c0341feb89a.

## First test while parked

1. Keep other phones from connecting to the receiver. Open the car's
   Bluetooth pairing screen. The Core2 initiates discovery and connection.
2. Hold B to enter Setup. Select Bluetooth and press B. Choose Find devices
   and select MG BT_EFBF. Check address EC:5B:73:17:EF:BF on the action page.
   Select Pair and connect, or Connect if already saved.
3. If both displays show six digits, compare **all six**. Reject is initially
   selected. Only if they match, press C to highlight Accept and press B.
   Confirm on the car as well. Hold B to reject. If a receiver expected to
   show a code unexpectedly asks for code-free pairing, reject and investigate.
4. A Just Works peer has no number. Only approve an identified receiver you
   control. In passkey display mode enter the displayed number on the peer.
   For PIN or passkey input, use A/C to choose a digit, Backspace, Send or
   Reject. Tap B to apply. A PIN is 1–16 digits or exactly 16 if required.
   A passkey requires six digits. The interactive deadline is 25 seconds.
5. Select the Bluetooth music source on the car. Check actual radio audio,
   stereo, volume and the Now Playing icon. The speaker remains active until
   media STARTED. Never photograph or share a pairing screen with the code.
6. In Bluetooth Diagnostics verify Bonded and Started. Test power cycling
   the Core2 and then the car separately. Verify reconnection and sound
   without re-pairing. A saved name alone cannot prove a bond.

## Diagnosis without a serial monitor

Open Setup → Bluetooth → Bluetooth Diagnostics. The first page is the latest
attempt this boot. C steps into SD records, newest first. A steps toward the
live view. B returns. Photograph this diagnostics page after failure.
N/A means no observed result. The last drop can precede the current attempt.

- HCI 0x04 means controller page timeout. A six-digit confirmation cannot
  fix a failed ACL page. HCI 0x00 confirms a baseband connection only.
- The HCI row gives actual ACL completion time. Quiet/Live indicates
  acknowledged HTTP withholding or ordinary reads. Seconds in that row
  describe the whole attempt, including user input.
- SDP Sink OK means the existing A2DP lookup reported an audio sink.
  Failed may reflect transport or service lookup failure. An early abort
  can leave Search as the last observation. A2DP Started is historical
  for a completed attempt. A2DP 0/1 is the profile disconnect reason.
- Auth error numbers are ESP Bluetooth status values. SSP / PIN identifies
  the observed request method. An existing encrypted link can reconnect
  without a new prompt. Bonded comes from the controller host bond list.
- Pending means the display worker has a record awaiting a safe SD write.
  Wait for SD ready before switching power off. /BTLOG47.BIN rotates 20
  fixed 100-byte records with per-slot integrity checks. Failed writes
  retry. Abrupt power removal can lose an unwritten or torn slot. SD
  error indicates storage unavailable or a write failure. The live page
  remains available. Only summary fields and receiver name are recorded.

## Why these hooks exist

The pinned ESP32-A2DP 1.8.7 source constructor disables its SSP setup by
default. start_raw configures DisplayYesNo when enabled. Its previous GAP
handler accepted numeric requests, supplied a default legacy PIN and could
log pairing values. The application now handles all four pairing events.
[IDF 4.4.7 Classic GAP](https://docs.espressif.com/projects/esp-idf/en/v4.4.7/esp32/api-reference/bluetooth/esp_gap_bt.html)
provides the public replies. The peer and local authentication requirements
determine which method is actually selected.

[btc_dm.c](https://github.com/espressif/esp-idf/blob/v4.4.7/components/bt/host/bluedroid/btc/core/btc_dm.c#L468-L497)
confirms Just Works below GAP. The linked application gates positive
confirmations with one peer-scoped approval. [bta_av_aact.c](https://github.com/espressif/esp-idf/blob/v4.4.7/components/bt/host/bluedroid/bta/av/bta_av_aact.c#L954-L985)
starts a serialized sink lookup. The observer forwards that callback and
its borrowed result unchanged. These hooks depend on this exact ABI.
No extra discovery procedure, SDK rebuild, device class spoofing, HFP,
PBAP, coex, Wi-Fi power or TCP changes. The default base class of device is
unclassified. No car evidence yet establishes a phone-class requirement.

## Remaining acceptance

Test matching and mismatching codes, refusal, expiry and immediate cancellation,
then a previously bonded restart. Check the car, VAPPEBY Portable and Mi True
Wireless Earphones with GTA on LAN and WireGuard and Singapore public radio.
Check both output directions, rekey, volume, artwork, AC power cycles,
stack minima, low memory, queue drops and sustained playback. Continue
WG.04.6 quiet/live comparisons and check the final read-only Setup version
in both themes. A passing build alone cannot establish car compatibility.
