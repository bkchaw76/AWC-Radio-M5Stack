# WG.04.8 experimental car pairing

Use firmware.bin at 0x10000 on an existing WG.04.7 Core2 with the same
partition layout. Preserve NVS and the SD card. Do not erase the chip.

## Parked test

1. Disconnect the phone from the MG and leave the car's pairing screen open.
   Use Setup > Bluetooth > Find devices. Check the address EC:5B:73:17:EF:BF.
2. Select MG BT_EFBF > Pair only (car). This requests a Classic bond before
   audio. Use A/C to select and B to confirm. Accept a comparison only if
   both displays match. Reject unexpected requests. Never share the code.
3. After Bond saved, select the MG again and choose Connect. If Bond exists
   appears, use Connect with that record first. A saved device name alone
   does not establish a bond. On a confirmed stale key, forget only the
   Core2 on the MG and the MG on the Core2, then rediscover and pair again.
   Forget bond is also available for discovered devices without a saved row.
4. After each attempt open Bluetooth Diagnostics before retrying. Press B on
   the current summary for Trace. Use A/C to page and B to return. Photograph
   each page without the pairing dialog. The right column shows milliseconds
   since this request, followed by a hex code if present. The trace is live
   for the latest attempt only. A plus indicates truncated history. The SD
   archive still holds the last 20 summaries, accessible with A/C.
5. Confirm actual car sound, then test Core2 and car restarts independently.
   Test speaker fallback, VAPPEBY and Mi reconnect, GTA over WireGuard and
   Singapore playback with artwork. No physical acceptance is implied.

## Reading the trace

- Saved key is the local bond list. Key available is Bluedroid's in-memory
  key flag at an HCI key request. Neither reads the car's key database.
- Local/Peer IO and AuthReq report actual SSP capabilities and requirements.
  IO 01 means DisplayYesNo. CFM / Compare indicates the application received
  the numeric event. HCI auth done and HCI SSP done are controller results.
  GAP auth uses ESP status values. Check for Encryption on separately.
- Security flags are masked to 02 authenticated, 04 encrypted, 10 key known
  and 20 authenticated key. AV sec return 01 means started, 00 success.
- L2 pending shows the result and a separate status. Rejection 02 means bad
  PSM, 03 security block and 04 unavailable resources. AVDTP request codes
  identify commands. Responses and rejects are shown separately. A2DP open
  failures use BTA status (03 stream, 06 no endpoint). API 0 alone is
  inconclusive on a failed open. Missing events are unknown.
- Local HCI close records a submitted command. Its parameter 13 can be the
  reason sent to the peer. Remote ended 13 and Local ended 16 are controller
  completion reasons. Read them together with app and L2 close events.
  A disconnect after dedicated bonding can be normal.
- Roll back using tag WG.04.7, run 50085626344, same application offset.
