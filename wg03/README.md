# WG.03.1 Core2 speaker radio

Flash firmware.bin at **0x10000** on the verified WG.02 partition layout.
Keep NVS intact. Roll back with the tagged WG.03 application at the same address.
WG.03 SHA256 is f0f967bcb9023f191e6217b4ab730d337ddf5360f5c72dd98f9a1eb1cd703a4d.
This experiment retains .56's custom SDK, speaker-only playback and modem sleep.

Use A/C to select Album artwork or WireGuard in Setup and B to apply.
The saved artwork preference defaults off. Open Now Playing to view covers.
GTA uses the original server UDP text including DJ and talk segments.
Public streams use direct HTTP, native ICY when available and the .56
playback clock. The private server must offer an artwork ID matching the
audible title and artist. Use the server test branch below for direct Singapore listeners.
With the older server, only a coincident proxied listener can supply a match.
Expect station-logo fallback when no image is available. Keep any existing SD
logo files. No public stream is opened on the home server to refresh artwork.

## Singapore artwork test server

Use the existing Compose service with this build context, keeping its current
Dockerfile, UDP allowlist, volumes and published ports.

    https://github.com/bkchaw76/AWC_from_RPF9_Extractor.git#test/wg03-1-singapore-artwork

Tested source 8cdd25dbb368453d551e00155205efa40c23d3d1. The running production image is unchanged.
The optional AWS1 field carries the current AWQ2 token, selector 0 or 1 and
1–112 bytes of UTF-8. Only clients with artwork enabled and both audible
fields send this. The publisher scopes the pair to one subscriber and token.
All offers and chunk transfers retain their existing format. Older clients
do not send the extension. No second HTTP stream is required.

## Network

Home traffic uses 192.168.8.8 directly. Away from home the peer must route
192.168.8.8 and permit TCP 8088 and UDP 8089 both ways. The server checks the
source address it sees, which can be a VPN or translated LAN address. Check
the existing allowlist and return path if the verified socket reports tx but
no rx. A public stream can show WiFi-public and Connected concurrently.
Disabling WireGuard must stop private remote traffic, including artwork.
The native song text can still change with WireGuard disabled.

## Physical checks at 115200 baud

1. On LAN play a GTA station and confirm UDP route LAN, changing text and art,
   then DJ, ad or empty metadata with no stale cover. Validate SD hit and miss,
   Setup return, rapid station changes, both themes and volume overlay.
2. On hotspot test stable remote GTA for 30–60 minutes. Verify route WG,
   102400-byte prefill, one HTTP session across multiple rekeys and no
   unexplained speaker underruns, starvation, drops, restarts or audio gaps.
   Compare [NET], [SPEAKER], [WG Q], [NOW UDP] and [UI MEM].
3. Switch to CAPITAL 958 and LOVE 972. Expect direct broadcaster peers,
   32768-byte prefill, timed text and only matching covers. Toggle WireGuard
   repeatedly without reopening public audio. LAN playback stays direct.
   Test both LAN and hotspot with no server-proxied listeners. Compare
   [SG ART] fields, offer and match, then verify an SD miss, completed
   download and subsequent hit for the same ID. Test song changes during
   transfer and speaker playback, and verify the logo returns on no-artist
   cues. Artwork searches can miss even when the song is identified.
4. Disable during remote GTA and during artwork. Require immediate audio stop,
   invalidated artwork and no direct request. Re-enable and verify recovery.
   Interrupt the hotspot and alternate LAN and hotspot ten times. Check that
   route, source port and subscription refresh after each switch.
5. Track settled heap/stack and peak_ps. view and frame are persistent.
   cache_in_art is included in art. alloc_free counts display feed, view,
   framebuffer and artwork workspaces. art_aac_min is the lowest sampled
   AAC fill during a pending download, with -1 before the first sample.
   No monotonic memory loss, duplicate subscriptions or stuck deferred art.
   A connected socket leaves one more open than close. Disabling artwork
   frees the image workspace while the metadata feed stays active.
