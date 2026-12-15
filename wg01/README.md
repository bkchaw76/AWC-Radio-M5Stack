# Core2 WG.01

This is a USB-only, one-shot IPv4 test from 03.1.56 f2909eed8c10b1cf62a3730ff246c5fcd7607ae1. It replaces the running application. The display stays blank. There is no portal, radio player, TLS, audio or Bluetooth startup. The .56 radio project is untouched.

## Flash and provision

1. On the existing .56 or later Core2 layout, flash only firmware.bin at 0x10000 with erase disabled. Keep the existing partition table. Close ESPConnect and any serial terminal. If the board is left in the downloader, press the physical reset button.
2. Use a dedicated client profile whose public key is already registered on the home gateway. Keep the file outside the source checkout. The home gateway needs to route or NAT the peer to 192.168.8.8 TCP 8088, including the return path. Ensure that the test Wi-Fi allows UDP to the configured endpoint, DNS and NTP. An iPhone hotspot may need Maximize Compatibility for 2.4 GHz.
3. Open Windows PowerShell in the extracted directory. Use the following commands as appropriate.

~~~powershell
.\Import-WireGuard.ps1 -Port COM5 -ConfigFile 'C:\Private\core2.conf'
.\Import-WireGuard.ps1 -ConfigFile 'C:\Private\core2.conf'
.\Import-WireGuard.ps1 -Port COM5 -Test
.\Import-WireGuard.ps1 -Port COM5 -Delete
~~~

Port selection prefers a single recognized USB bridge then a single available serial port. Specify -Port if uncertain. The script uses built-in Windows PowerShell 5.1 and .NET. Enter the Wi-Fi name and password at the prompts. The password is hidden. Use -OpenNetwork only for a Wi-Fi network without a passphrase. The script never deliberately asserts DTR or RTS. A particular USB driver can still pulse control lines on open. Close other applications using the port.

4. Check three separate outcomes. PROFILE SAVED means local validation, NVS commit and readback succeeded. HANDSHAKE OK means the configured peer authenticated. HTTP OK means the bound TCP connection received a complete HTTP 200 catalogue-shaped body over WireGuard. An unreachable peer or HTTP failure leaves the newly saved settings intact. Re-import overwrites the single WG.01 record, including its Wi-Fi credentials. Save a separate original profile before replacing it.
5. Power-cycle and observe the automatic test after seven seconds at 115200 8N1. Use -Test to repeat with the stored profile. Delete requires typing DELETE. It removes only wg01/peer. Test again after power cycling to verify absence. PowerShell returns an error on failure. Use a terminal separately for a complete cold-boot trace.
6. Return to radio firmware by flashing the verified radio app at 0x10000 without erasing NVS. Delete the WG.01 record first if no longer needed.

## Supported profile

At most 4096 bytes, LF or CRLF, optional UTF-8 BOM and # comments. Exactly one [Interface] with PrivateKey and one IPv4 Address (optional prefix, applied as an individual /32). Exactly one [Peer] with PublicKey, a DNS or IPv4 Endpoint with port, and one AllowedIPs route 192.168.8.0/24 or narrower covering 192.168.8.8. Optional PresharedKey and PersistentKeepalive (off or 0 through 65535 seconds). Keepalive is serviced only during the bounded transfer. Base64 keys must decode to 32 bytes. Use an assigned tunnel address separate from the uplink and home networks.

Make a dedicated copy of an exported profile if necessary. Full routes, IPv6, multiple addresses or routes, DNS directives, ListenPort, MTU, hooks, scripts, duplicate fields and unknown directives are rejected. Do not send a real .conf in chat, a ticket or a build. No keys are bundled or returned.

## Security and lifecycle

USB is trusted physical access. The 115200 8N1 protocol uses transaction IDs, explicit length, 128-byte stop-and-wait offsets, a four-second chunk deadline, 20-second overall limit and CRC32 over the Wi-Fi prefix and exact file. CRC detects corruption, it does not protect against deliberate modification. Never use an untrusted serial bridge. Invalid transfers leave the current NVS blob unchanged. No read/export command exists. NVS and USB are not encrypted by this experiment. Logical deletion cannot guarantee forensic flash erasure. No eFuses are programmed.

The firmware uses the upstream WireGuard core and reference primitives at cfba91666590e86bd67842c71cedf9a423be823a. The ciniml wrapper at 3048281829d14a3050faa19cfbe47146e33c0765 selects a default tunnel and wildcard route. Its netif layer and upstream wireguardif.c are both excluded. The custom adapter is an initiator only with one fixed connected UDP peer, three bounded attempts and a 20-second transfer. No endpoint roaming, responder sessions, background VPN, long-running rekey or forwarding. Wi-Fi stays the default. The single TCP PCB binds to the wg interface and source, with an IPv4 TCP route filter in both directions. DNS and NTP use Wi-Fi. HTTP has no direct fallback or redirect handling. The response checker verifies HTTP status, Content-Length, complete framing and array delimiters without storing or logging the catalogue. It does not validate every station.

## Memory audit

- No new task. Arduino loop owns all crypto. The existing TCP/IP thread only configures lwIP, enqueues bounded output, consumes input and processes the incremental HTTP response. Cross-core flags, netif control and task stacks stay internal. The protocol core retains two 32-byte static public hashes. Small fixed locals, key derivation intermediates and hardware/driver resources stay under SDK control.
- prepare.py copies an explicit list of pinned core and refc files, checks for dynamic allocator calls and moves X25519, ChaCha20, Poly1305, BLAKE2s, HMAC, shared-secret and keypair temporaries into typed storage. This is single-owner and non-reentrant. No changes to the cipher suite or WireGuard message format. The stock interface allocation and its five packet allocation sites are never linked.
- The temporary import block contains 97 Wi-Fi bytes, 4096 profile bytes, a sentinel, validation workspace and parsed record. It is scrubbed and released before network testing. The 338-byte NVS record uses one namespace and blob. All explicit heap requests check both endpoints for PSRAM residency. Allocation failure stops the test.
- Session storage contains one peer and workspace, a 1313-byte UDP input area with oversize detection, three 1312-byte transmit slots and five 1280-byte receive slots with custom pbuf ownership. No per-packet application heap allocation. A chained transmit packet is copied once into its final encryption slot. Receive decrypts into the actual custom pbuf. Header parsing retains one 256-byte line. Disconnect waits for TCP/IP queue ownership before scrubbing. On incomplete cleanup storage is retained safely until physical reset.
- WG OWN reports application heap bytes, peak, request/free/failure counts and static tunnel control size. SDK UDP/TCP PCBs, driver/DMA buffers, sockets, DNS, timers, SNTP, UART, NVS internals and task stacks are excluded. Use WG MEM for whole-system effects. UDP byte counts exclude IP/UDP headers. Authenticated bytes include the verified handshake response and accepted transport messages. Compare post-cleanup heap across repeated runs after Wi-Fi settles.

## Validation

Actions builds the isolated wg01 project with the .56 toolchain, partitions and verified SDK overlay. A 32-bit host harness compares the relocated core against an independent ephemeral responder with and without a PSK. It checks encrypted data both ways, corruption, replay, route bounds, profile failures, CRC and fragmented HTTP. It cannot establish device heap margins or actual connectivity.

Test both a separate Wi-Fi uplink and the hotspot. Record at least five runs per link. Check independent gateway handshake counters, HTTP 200 body length, no growing heap loss, balanced application allocations, no resets and no direct HTTP when the peer is offline. Test an unreachable endpoint, blocked home TCP port, unsupported profile, interrupted USB transfer, replacement, deletion and cold boot. Restore the working profile after negative network tests.
