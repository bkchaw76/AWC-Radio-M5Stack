"""WG.03 production wiring, independent of mock network tests."""
from pathlib import Path

def source(name):
    return (Path("src") / name).read_text(encoding="utf8")

app=source("main.cpp")
view=source("NowPlaying.cpp")
album=source("AlbumArtwork.h")
manager=source("wg/Manager.cpp")
policy=source("wg/Policy.h")
assert 'remoteTarget=100*1024' in policy
assert 'singaporeMetadata->strip(chunk,wire,h)' in app
assert 'addRequestHeader("Icy-MetaData"' in app
assert 'getReplyHeader("icy-metaint")' in app
assert 'directIcy=internet && singaporeMetadata' in app
assert 'wg02::direct(stationNames[currentStation])' in app
assert 'a2dpPtr->begin(' not in app
assert 'savedOutput=PlaybackOutput::Speaker;' in app
assert 'radioBt::service(' in app and 'radioBt::connected()' in view
assert 'uint8_t chunk[384]' in app and 'speakerConfig.task_pinned_core=1;' in app
assert 'WireGuard (on)' in policy and 'WireGuard (off)' in policy
assert 'wgEnabled==lastEnabled' in source('SetupPanel.h') and 'artwork==wasArtwork' in source('SetupPanel.h')
assert 'wg02::openMetadata(path,udp.port)' in view
assert '::socket(' not in album and '::connect(' not in album
assert 'udp.closePeer()' in view and 'udpMetadata->closePeer()' in view
assert '::getpeername' in manager and '::getsockname' in manager
udp=manager.split('int openMetadata(')[1].split('} // wg02')[0]
assert 'bindHome(s,addr,sizeof(dst),path)' in udp and 'lwip_bind' in udp
assert 'peer.sin_port!=dst.sin_port' in udp and 'src.sin_addr.s_addr!=expected' in udp
assert 'src.sin_port' in udp and 'path!=metadataPath()' in udp
assert 'SO_BINDTODEVICE' in manager and 'netif_set_default' not in manager
assert 'udpMetadata->match(view->title,view->artist,view->positionedText)' in view
assert 's.image.accept(data,length,token,s.nonce)' in album and 's.image.verified()' in album
assert 's.cache.lookup(s.image)' in album and 's.cache.save(' in album
assert 's.nextCredit=now+350' in album and 's.attempts>=4' in album
assert 's.budget.ready' in album and 'wg02::roomForArtwork()' in album
assert 'heap_caps_malloc(sizeof(Work), psramCaps)' in album
assert 'heap_caps_malloc(sizeof(UdpMetadata),psramCaps)' in view
assert 'heap_caps_malloc(sizeof(View), psramCaps)' in view
assert 'wg02::metadataPath()' in album and 'job.current()' in album
assert 'album.cancel()' in view and 'AWX1' in view
assert 'AWC_RADIO_CHUNKS_H' in source("RadioChunks.h")
assert 'AWC_UDP_ARTWORK=1' in Path('platformio.ini').read_text()
print('PASS WG.03 private route checks, single socket, PSRAM, playback gates and GUI')

assert view.index('singaporeMetadata->snapshot(') < view.index('serviceFeed(request,stationName,*view)') < view.index('udpMetadata->match(')
assert 'request.singaporeMetadata && view.positionedText' in view
assert 'udp.hint.select(artwork && positioned,view.title,view.artist)' in view
assert 'udp.hint.pending && udp.art && positioned && request.currentStation()' in view
assert 'udp.path==wg02::metadataPath() && wg02::roomForArtwork()' in view
assert 'udp.hint.field(udp.bytes,udp.token,now,' in view
print('PASS playback-selected Singapore hints on existing LAN/WG socket')
