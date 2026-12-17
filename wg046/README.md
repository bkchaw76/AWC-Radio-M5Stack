# WG.04.6 Core2 experimental radio

Flash firmware.bin at 0x10000 on the existing Core2 radio partition layout.
Preserve NVS and the SD card. Do not flash this application at 0x0000.
Rollback uses the WG.04.5 application at 0x10000 from tag WG.04.5,
f2abb140ccb7ae02eb45865420aeaaa603161e50, run 49848932049.
SHA256 9f37f409a03b8ac93f433b0a1a1dcafdb602b7a31e5196739b86329122001de4.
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

## WG.04.6 controlled comparisons

Confirm Firmware version is the last Setup row and shows WG.04.6 on both
themes. B does nothing. Check A/C wrap and the separate three status pages.

1. Leave USB input idle for the normal 32 KiB LAN/public prefill. Select
   GTA over LAN and record BUFFER target=32768 and prefill_ms. Keep
   volume, channel, receiver placement, station and competing devices fixed.
2. For the optional trial, send the exact line `WG046 LAN100` at 115200
   baud, terminated by CR or LF. Keep the monitor open to avoid a reset.
   Wait for INPUT lan100_armed=1. Change to another local GTA station.
   Check BUFFER target=102400. To test the same station, start each trial
   on a different station and return to the station under test.
   The trial is consumed on the next successful new LAN GTA selection.
   Cancel a pending command with `WG046 LAN32` or a reboot. No NVS write.
   WG045 and WG044 commands remain valid.
   Public streams, ordinary recoveries and remote prefill are unchanged.
   The optional larger initial reserve can add several seconds of delay
   or metadata lead. Compare those costs before drawing conclusions.
3. Wait for steady playback. Capture PAGE DECISION for each dial. A zero
   budget keeps HTTP active. A deferred ACL wait has n=0 and is excluded.
   The first dial can qualify. Three seconds at 125% of the faster of two
   recent consumption windows plus 1024 bytes, at least 24 KiB, protects
   audio. Allow another 300 ms or the measured HTTP wake, poll and read
   peaks plus 5 ms, whichever is greater. Check PAGE NET aac_low against
   the protected level. A physical timing overrun is still possible.
   PAGE REFILL shows first AAC progress and actual restoration after two
   healthy windows. At eight seconds the veto expires. restored_ms=-1
   still means no confirmed full refill. A stable partial refill requires
   fresh data, two windows at 95% or better, no more than one receive block
   of net decline and evidence of recharge for larger shortfalls. The
   first plateau caps the charge for the missed peak at 4096 bytes.
   Subsequent deficits against that reference increase the protected
   floor. Repeat the n=61 case and compare pending, expired, restored,
   stable_partial, refill_unstable and refill_debt with the measured fill.
4. Record each first attempt and all retries separately. Test manual
   disconnect/reconnect and physical receiver power-off/on separately.
   Record acl-drain, acl-released or acl-guard-expired when applicable.
   Keep other paired phones disconnected from the test receiver. Compare
   Bluetooth-only readiness at power-on with already-awake peers. Use
   matched controls with HTTP stopped. Only HCI status identifies the
   reported failure. rf_api=not_called means policy was never overridden.
5. Compare five-second CPU0/1 samples, BT STACK, PAGE STACK, RAM WINDOW
   and LOW with WG.04.5. The app_hci fields separate BtAppT/hciT from
   other tasks. RAM WINDOW samples every 250 ms and checks largest block
   during activity or low memory. LOW is historical. Activity bit 256
   marks station logo work. Record dips below 20480 bytes. Do not infer
   a particular allocator from correlated flags alone.
6. Compare cached and uncached ART COST read_max_us, UI read/JPEG ticks,
   SD data time, NOW UDP ui_gap_ms and touch responsiveness. INPUT gaps80
   counts poll gaps >=80 ms, trace_drop counts missing diagnostic records.
   Contacts entirely between polls cannot be counted. Confirm actual
   misses by comparing physical taps with responses.

## Compare with WG.04.5

- PAGE PREP shows the delay until the HTTP worker agreed to hold reads,
  the time from acknowledgement to dial and the remaining budget.
  The worker has 40 ms to respond. Aim for 60 ms of lead, shorter on
  small budgets. At most 100 ms of preparation counts against the pause.
  Timeouts or unsafe reserves keep HTTP active. Do not infer RF silence
  or a particular TCP receive window from a worker acknowledgement.
- PAGE RETRY reports scheduled backoff and extra time after the retry
  became due. During this single opportunity HTTP continues receiving.
  Reproduce the retry due 751 ms before the pending refill veto expires.
  Check a stable plateau, a declining buffer and cancellation. A late
  decoder iteration can overshoot a deadline. Never renew the deadline.
- PAGE TCP is a two-second observation from release. Compare first AAC
  arrival and worker wake delay with cumulative AAC bytes before 250,
  500 and 1000 ms. idle_max includes the trailing gap. low_2s samples
  pre-publication fill. backlog estimates staged HTTP data, including
  the read and cached remainder. It cannot see all lwIP or peer queues.
  recovery_ms marks two consecutive 500 ms bins at 95% of measured
  consumption. A missing observation is -1. Check PAGE REFILL separately
  for full restoration. A changed session cancels an unfinished sample.
- PAGE TOTAL counts media STARTED over completed non-cancelled dials
  separately for manual and automatic connections. PAGE STARTED covers
  the sequence from first eligible request through retries to handoff.
  Use attempt IDs and physical actions to compare receiver availability.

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
Perform ten manual speaker-to-Bluetooth cycles for each receiver on
each of GTA LAN32, GTA LAN100, GTA WireGuard100 and Singapore public32.
This gives 80 non-cancelled trials. Re-arm LAN100 on every fresh station
selection for that condition. Record first media STARTED without retry
and eventual STARTED as separate fractions of completed trials. Record
cancellations separately and exclude them from both denominators. Track
power-off/on recovery separately. Compare BT END with the physical action.
Only peer reason 21 explicitly reports power-off. Reason 19 is a remote
close and reason 8 a link timeout. A later GAP event can refine the result.
Keep receiver, location and channel fixed and compare WG.04.5. Include loss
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
HCI 4 with actual quiet time. A GTA LAN stream maintaining 33 KiB will normally
leave HTTP reception active. There is no promise of RF silence.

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
   Compare with WG.04.5 under equivalent radio and SD conditions.
4. Reproduce a controlled slow link. Check normal short stalls, one
   sustained hold, recovery, Wi-Fi interruption, exit to speaker and
   station change during the hold. Confirm the stream and text stay
   synchronized and the HTTP worker retains at least 1024 stack bytes.
   Report any further HCI 4, allocation failure, missed audio or task
   watchdog. Automated checks alone cannot establish hardware acceptance.
