# WG.04.3 Core2 experimental radio

Flash firmware.bin at 0x10000 on the existing Core2 radio partition layout.
Preserve NVS and the SD card. Do not flash this application at 0x0000.
Rollback uses the WG.04.2 application at 0x10000 from tag WG.04.2,
237b0ab09ff18dfd68dafcf4c59eb8017b83bc4f, run 49664967838.
SHA256 c067184ffc04a11b7450fee821c0ce2725d682ec60cd30a57ff4b1087f1329d1.
Use companion server 8cdd25dbb368453d551e00155205efa40c23d3d1 unchanged.
Keep WG.03.1 as the speaker-only checkpoint.

## Controls

1. Hold B to enter Setup. Select Bluetooth with A/C and press B.
2. Select Enable Bluetooth or choose Find devices directly. Put the
   Classic A2DP speaker/headphones into pairing mode. The elapsed seconds
   and number of nearby devices appear at the top. Select Cancel scan or
   hold B to leave. New scans require a manual request.
3. A/C scroll through the devices. B opens actions for the selected address.
   Use Pair and connect or Connect. If discovery is still running the manager
   waits for GAP to confirm that it stopped. Check the address in the heading
   for identical names. Unnamed candidates show the address suffix.
4. Connected means a live A2DP link. The Setup row shows the name only
   while connected. Check Bluetooth Status for the full address and current
   output. A bright Bluetooth icon with a dot indicates a live connection.
   Internal audio continues until media starts. Turn the receiver volume down
   before the first test since audio can move to the Core2 automatically.
5. Disconnect keeps the preferred device for the next startup. Forget requires
   confirmation and removes the Classic bond and the saved entry. Disable
   Bluetooth or select Internal Speaker to stay on speaker across reboots.
   Holding B in the manager returns to Setup. Hold B again to exit.

The default is Off. The old .56 address, if present, can appear as an unnamed
saved device on first use. Up to eight saved and sixteen additional nearby
devices are supported. Discovery uses Audio Sink UUIDs and audio device class
hints. Final compatibility is determined by the A2DP connection. This is
Classic Bluetooth source mode, without BLE Audio or a custom PIN keyboard.
Inquiry temporarily transfers active Bluetooth playback to the Core2.
If browsing without selecting another receiver, leave the menu to reconnect.
A previously initialized controller stays resident when disabled. The off
state prevents inquiry and connection attempts. A cold boot with Bluetooth
off skips controller initialization.

## Controller observations

Group lines by attempt n. PAGE priority describes the application's network
window only. A session change, guard deadline or A2DP callback can end it
before GAP delivers ACL completion. Look for hci and acl_ms on BT LINK,
including acl-late. Treat hci=-1 as unknown even when acl_ms is zero.
ESP-IDF 4.4.7 uses a default page timeout of 8192 slots (5120 ms).
Only a reported status 4 confirms a page timeout. Peer power loss, RF
contention and peer scan availability need independent measurements.

LINK TIME reports delay from dial to the first A2DP connection and first
media STARTED. start_ms measures the interval between them. Values of -1
mean unobserved. ps gives esp_wifi_get_ps at entry, after submitting a
live dial, and at network priority release. No power or coexistence settings
are changed. rf=default describes application policy, not measured airtime.
under_bt_sp counts Bluetooth and speaker shortages since attempt start.
PAGE STACK samples remaining stack minima when reporting, in bytes.
BT RECOVERY runs from observed unexpected disconnection to media handoff.
Measure cold boot, power off for multiple retries and power on with the
receiver in range, both with audio playing and with HTTP stopped.
Require zero speaker underruns through each reconnect.

## Paging experiment

Repeat the acceptance matrix independently with VAPPEBY Portable and Mi
True Wireless Earphones. Record first-attempt and eventual success separately.
Keep receiver, location and channel fixed and compare WG.04.2. Include loss
by power cycling the receiver, cancellation, station changes, Wi-Fi switching,
iPhone hotspot and a WireGuard rekey during paging. Confirm no overlap,
stable speaker audio and media STARTED before handoff. Test cached and
uncached artwork, Singapore mono, GTA stereo and volume.

Watch PAGE and BT LINK for target, outcome, elapsed and recovery time.
Compare PAGE NET aac (start, low, end) with paused_ms. Divide quiet_rx by
paused_ms and multiply by 1000 to compare with pre_Bps. Skip zero-duration
and startup samples. rx_bytes includes the whole observed window. The passive
counter samples network-interface input, including WG packets. It excludes
RF retries, management, ACK airtime and traffic transmitted by the Core2.
Compare AP per-client bytes, retries and airtime over the same interval,
and server captures for TCP receive-window closure and reopening. Correlate
HCI 4 with actual quiet time. A LAN stream maintaining 33 KiB might only
permit about half a second of suspension. There is no promise of RF silence.

## Interpretation at 115200 baud

- BT LINK gives the attempt, age, ACL completion delay and decimal status.
  A missing observation is -1. HCI 4 means page timeout. Codes 13–15
  mean controller-reported connection rejection. Reason 19 indicates
  remote termination. A2DP 0/1 alone distinguishes normal/abnormal only.
  Compare dial, connected, media, cancellation, auth, app timeout and
  later ACL teardown separately. A 5.13 s failure is suggestive only.
  Manually selected peers get up to two retries on confirmed page timeout
  after 3 and 6 s plus 0–999 ms jitter. Saved automatic reconnect uses
  3, 6 and then 9 s plus 0–999 ms jitter after a lost link or page failure. Optional art
  pauses during negotiation. No controller resets or RF parameter changes.
- CPU0/1 percentages sample the scheduled task at 1 kHz. BT lists
  controller, BTU and BTC. Speaker lists feeder and mixer. Loop includes
  the decoder. Other includes unknown handles. ACT cpu_hooks=3 means
  both cores registered. Tick aliasing, interrupt time and disabled ticks
  limit precision. CPU percentages do not measure radio airtime.
- LOW records when a new historical minimum was observed, with the free
  heap, largest block and PSRAM at observation. Changes coalesce until
  the next report. ACT combines flags across the report. Add flags
  1 download, 2 JPEG, 4 SD, 8 LCD, 16 handshake/rekey, 32 network recovery
  or prefill, 64 Wi-Fi management, 128 Bluetooth. This cannot identify
  an individual allocating caller. Compare BT MEM and stack margins.
- FLOW reports session, polls, empty polls, maximum offered bytes,
  maximum transport idle and HTTP wake delay beyond the requested sleep.
  Compare HTTP RX gaps, read/poll cost, boundary/full waits, WG Q and
  NET rates. Offered bytes may be limited by HTTP framing. Compare
  server emission and TCP receive windows independently when diagnosing
  a slow stream. Coexistence guards cannot observe lost RF slots.
- With active Bluetooth only, at least 400 ms of sampled simultaneous
  AAC and PCM exhaustion within one second and low remaining fill can
  request a same-session hold. The normal silence path runs until the
  existing local 32 KiB or remote GTA 100 KiB target, an output change
  or a session boundary. Count hold time separately from underruns.
  A 30 s failed refill permits one HTTP renewal through the existing
  boundary protocol. It rearms after 60 s of eligible playback with
  at least 16 KiB. Ordinary dead, idle and link loss rules continue.
- ART FLOW records time since lease to selection of matching ID, age,
  first request, sent/received counts and maximum observed reply delay
  from last send including client scheduling. Stage 0–5 means download,
  decode, lookup, read, save, done. ART HOLD groups denied checks.
  A busy tunnel prevents transmission but preserves healthy memory
  history. A new low, stale observation or pressure still resets it.
  ART COST separates SD save span, summed time inside cache calls,
  data-write calls and sampled on-core UI ticks during cache calls.
  Driver waits and preemption are included in call times. These are
  not bare SD bus timings. UART reports are best effort.

## Physical acceptance required

1. Keep the same receiver, channel, distance and station for comparisons.
   Establish a LOVE 972 control. Record 10 consecutive first-try GTA
   reconnects on LAN and 10 on WireGuard. Count retries separately.
   During pairing, cancellation, remote power loss and switching, verify
   no overlap or premature handoff. Verify actual name, discovery,
   multiple devices, forget, reboot persistence and volume.
2. Run GTA for at least 60 minutes per route. Capture FLOW, CPU,
   BT LINK, HTTP RX, NET, PCM, WG Q, ACT and LOW. Check steady-state
   underruns, loss, queue drops, rekey, station changes and Wi-Fi changes.
   Compare with speaker playback, artwork off and the same LAN source.
   Confirm no repeated starvation, progressive heap loss or watchdog.
3. Time an uncached Back Country Radio image from selection to LCD.
   Repeat cached, on both routes. Check Singapore art, talk fallback,
   rapid switching, stereo, mono, speaker, spectrum, controls and themes.
   Compare with WG.04.2 under equivalent radio and SD conditions.
4. Reproduce a controlled slow link. Check normal short stalls, one
   sustained hold, recovery, Wi-Fi interruption, exit to speaker and
   station change during the hold. Confirm the stream and text stay
   synchronized and the HTTP worker retains at least 1024 stack bytes.
   Report any further HCI 4, allocation failure, missed audio or task
   watchdog. Automated checks alone cannot establish hardware acceptance.
