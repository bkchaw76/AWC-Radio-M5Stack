"""Integration invariants beside the host tests. No profile or Wi-Fi secrets."""
from pathlib import Path

src = Path('src')
app = (src/'main.cpp').read_text()
pump = (src/'wg/Manager.cpp').read_text()
ui = (src/'SetupPanel.h').read_text()
cfg = Path('platformio.ini').read_text()
# WG.04 supersedes mandatory speaker-only with opt-in, deferred startup.
bt = (src/'BtManager.h').read_text()
assert 'a2dpPtr->begin(' not in app and bt.count('a2dpPtr->begin(')==1
assert 'p.saved.enabled || p.erase.valid()' in bt and 'cfg.auto_reconnect=false' in bt
assert 'p.putUChar("audioOutput"' not in app and 'savedOutput=PlaybackOutput::Speaker' in app
assert 'NET_CAP=262144;' in app and 'RECOVERY_PREFILL=32768;' in app
assert 'speakerConfig.task_pinned_core=1;' in app
assert 'uint8_t chunk[384]' in app and 'url.setPowerSave(true)' in app
assert 'AWC_UDP_METADATA=1' in cfg and 'AWC_UDP_ARTWORK=1' in cfg
assert 'netif_set_default' not in pump and 'SO_BINDTODEVICE' in pump
assert 'wg02::direct(stationNames[currentStation])' in app
assert 'viaTunnel=!internet && !wg02::isLan()' in app
assert 'streamTarget.store(wg02::prefill(remote,RECOVERY_PREFILL))' in app
assert 'netFill()>=streamTarget.load()' in app
assert 'netData+NET_CAP' in app and 'external(sizeof(wg02::RadioSocket))' in app
assert 'localIP())!=uint32_t(WiFi.localIP())' in app and 'remotePort()!=port' in app
assert 'wg02::publicHost(host,port)' in app and 'wg02::publicAddress(address)' in app
assert 'if(remote)vpn.release()' in app and 'if(stale())continue;' in app
assert 'wgCut.load()==wgCutAck.load() && netOnline' in app
assert 'wg02::shouldRevoke(' in app and 'if(remote)vpn.begin(' in app
assert 'delay(3000)' not in app.split('static void networkTask(void*){')[1].split('static bool resetCodec')[0]
tunnel = (src/'wg/Tunnel.h').read_text()
assert 'netif_set_default' not in tunnel and 'netif_set_ipaddr' in tunnel
assert 'tunnel.serviceLink();' in pump and 'currentLink(tunnel.active' in pump
assert 'if(tunnel.bound.load() || tunnel.pending.load())' in pump
assert 'verifyRemote' in pump and '::getsockname' in pump and '::getpeername' in pump
assert 'tunnel.active.store(id)' in pump and 'if(!transmit(id,data,proto.seal(data,0))' in pump
assert 'xTaskCreatePinnedToCore(networkTask,"awc-http",4096,nullptr,1,nullptr,0)' in app
socket = (src/'wg/RadioSocket.h').read_text()
assert 'O_NONBLOCK' in socket and 'dialRemote(fd,id)' in socket
assert 'verifyRemote(fd,generation)' in socket and 'if(!streamCurrent(generation))' in socket
assert 'flush(' not in socket and 'delay(' not in socket
assert '++t.rejected;' in tunnel and '++t.rejectedFin;' in tunnel and '++t.txFull;return ERR_MEM' in tunnel
assert 'wg02::tap(' not in app and 'fallbackTap' not in app
apply = app.split('}else if(radioButtons.BtnB.wasClicked()){',1)[1].split('if(selected==SetupItem::Theme)',1)[0]
assert 'if(selected==SetupItem::WireGuard)' in apply and 'wg02::toggle();' in apply
assert app.count('wg02::toggle();') == 1
row = ui.split('if(item==Item::WireGuard) {',1)[1].split('} else if (!inMenu',1)[0]
assert 'text(wg02::settingLabel(wgEnabled),16,y)' in row and 'wgEnabled!=lastEnabled' in row
assert 'wgState!=lastState' in row and 'middle_right' in row and 'wg02::label(wgState)' in row
assert 'fillRoundRect' not in row and 'fillCircle' not in row and 'fillScreen' not in row
assert 'p.getBool("enabled",true)' in pump and 'p.putBool("enabled",on)' in pump
toggle = pump.split('void toggle() {')[1].split('void releaseRoute')[0]
assert 'invalidate();' in toggle and 'close(' not in toggle and 'stop(' not in toggle
assert "ESP.restart(" not in app
for step in ("ntp","endpoint-dns","udp","handshake"):
    assert 'stage("'+step+'"' in pump
wifi = (src/'WifiManager.cpp').read_text()
assert 'stage("association","ok"' in wifi and 'stage("dhcp","ok"' in wifi
assert 'wifiBackoff.take()' in wifi and 'recovery.take()' in pump
assert 'clockReady(time(nullptr))' in pump and 'valid-clock-skip' in pump
assert 'NVS_READONLY' in (src/'wg/Settings.h').read_text()
assert 'NVS_READWRITE' not in (src/'wg/Settings.h').read_text()
print("PASS speaker-first, split socket binding, B Apply and preference persistence, read-only WG.01 profile and public continuity guards")
