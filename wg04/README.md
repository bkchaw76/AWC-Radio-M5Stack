# WG.04 Core2 radio and Bluetooth devices

Use firmware.bin at 0x10000 on the verified WG.03.1 partition layout.
Keep NVS, WireGuard profiles and the SD cache. Keep the companion server
8cdd25dbb368453d551e00155205efa40c23d3d1. No TLS or server update.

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

## Physical validation at 115200 baud

- First boot off. Compare speaker sound, spectrum, volume, AAC fill, artwork
  and both themes with WG.03.1. Confirm no Bluetooth initialization.
- Inspect [BT MEM] before and after initialization, scan, connection,
  output change, loss and recovery. [BT] phase numbers 0–6 mean idle,
  searching, cancelling, dialing, linked, closing and removing. Check
  [BT STACK], [PCM], [BT STAT], [PACE], [UI MEM], [NET], [WG] and [WG Q].
  Distinguish Wi-Fi interruptions from rejected modem-sleep preconditions.
  Neither counter directly measures RF timeslot contention.
- Repeat discovery and cancellation at least 20 times, including selection
  during inquiry, duplicate names, a powered-off receiver and failed pairing.
  Test switching between two receivers, disconnect, power cycle, auto reconnect,
  confirmed forget, reboot, and explicit off. Check no stale name, simultaneous
  output, runaway retries, persistent stack or heap decline or watchdog reset.
- Compare LAN and iPhone hotspot with the same receiver. Check GTA TCP via WG
  across two rekeys, Singapore public audio with private UDP offers and artwork,
  SD miss and hit, station changes, Wi-Fi failure/recovery, loss and reconnection.
  Run 60 minutes per output. Record startup/switch transients separately from
  steady-state underruns, missing bytes, stalls, drops and queue pressure.
- Roll back by flashing the WG.03.1 application at 0x10000 without erasing NVS.
  The tag points to 61925058ce2fd70f4c898b6038f42f4483246ee6.
  SHA256 8c1980589804541fc1b0789489b1dc4c65e47ae35f75d3f9c2a7775db5832ad3.
  Rolling back firmware does not undo an explicit bond removal.
