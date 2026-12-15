# WG.02 — Core2 speaker streaming experiment

Flash firmware.bin **only at 0x10000**, over WG.01 or the verified .56 partition layout.
Do not erase NVS. The WG.01 USB importer works with WG.01 firmware only.
WG.02 opens the existing wg01/peer read-only. It tries the radio Wi-Fi profiles first,
then WG.01 Wi-Fi if Auto Connect permits it and the network isn't already listed.

Hold B for Setup. Use A/C to select WireGuard, then press B to apply.
WireGuard (on) or WireGuard (off) shows the preference. The right side shows
the live connection status. The preference defaults on and is saved in wg02/enabled. Disabled blocks
tunnel use. Disconnected means no authenticated session, including when the route
is local or public. Connecting covers clock sync, DNS and handshake. Connected
requires an authenticated handshake. OFF revokes the session without removing
the peer. Previously buffered audio can finish playing.

The home catalogue is checked at startup and after Wi-Fi management. On the
192.168.8, .30 and .40 /24 networks, try the direct server first. Else use
WireGuard only for 192.168.8.8:8088. No default VPN route. If the server is
unavailable use cached GTA names (up to 1536 bytes), or Emotion 98.3 and the
seven public streams if no list was saved. The catalogue is refreshed on the
next successful startup. A cached public station logo is optional.
Public AAC uses the seven known StreamTheWorld HTTP mounts directly. These
public streams are unencrypted and depend on broadcaster availability.
No A2DP startup, UDP Now Playing, album downloads, remote TLS or server changes.

## Hardware test at 115200 baud

1. On a home AP verify LAN, GTA sound and no WireGuard exchange. Change themes,
   check both labels and the right-aligned status. Tapping the row should do
   nothing. Each short B press on WireGuard should change the preference once.
2. On iPhone hotspot with ON, check the profile and IP log, Connecting then
   Connected, GTA audio, [WG] rx/tx and repeated handshakes across 6 minutes.
   Track [PCM], [SPEAKER], [NET], stack, internal heap, largest block and PSRAM.
3. Switch between GTA and CAPITAL 958 or LOVE 972. During public playback toggle
   repeatedly. Require route=WiFi-public, continuous audio and no stream reopen.
4. Disable during remote GTA. Verify no direct retry, then enable and verify
   automatic recovery. Power cycle with OFF away from home, check Setup is
   accessible, re-enable and confirm the saved profile still works.
5. Interrupt Wi-Fi, return to LAN, and inspect recovery and stack margins.
   Turn the hotspot off for a minute and back on. Check association vs DHCP
   results, valid-clock-skip or NTP, endpoint DNS, UDP, and handshake timings.
   [WG PREP] ms is elapsed time (scheduled delay for backoff-ms). Code is the
   Wi-Fi disconnect reason, socket errno or handshake attempt count where relevant.
   Independent retry timers grow from 2 to 32 seconds. During recovery check
   that WireGuard stays on, the status leaves Connected, and playback resumes.
   Invalid includes bad authentication and malformed packets. Replay counts
   authenticated duplicates or stale counters. Other drops include queue pressure,
   rejected inner packet routes and failed data sends.
   Test the hotspot away from any overlapping home subnet. The LAN probe is a
   reachability check, not server authentication. Protect serial logs (SSID/IP).
6. Roll back by flashing the tagged WG.01 firmware.bin at 0x10000 without erasing.
