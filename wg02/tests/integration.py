"""Integration invariants beside the host tests. No profile or Wi-Fi secrets."""
from pathlib import Path

src = Path('src')
app = (src/'main.cpp').read_text()
pump = (src/'wg/Manager.cpp').read_text()
ui = (src/'SetupPanel.h').read_text()
cfg = Path('platformio.ini').read_text()
assert 'a2dpPtr->begin(' not in app and 'startBluetooth(' not in app
assert 'p.putUChar("audioOutput"' not in app and 'savedOutput=PlaybackOutput::Speaker' in app
assert 'NET_CAP=262144;' in app and 'RECOVERY_PREFILL=32768;' in app
assert 'speakerConfig.task_pinned_core=1;' in app
assert 'uint8_t chunk[384]' in app and 'url.setPowerSave(true)' in app
assert 'AWC_UDP_METADATA=0' in cfg and 'AWC_UDP_ARTWORK=0' in cfg
assert 'netif_set_default' not in pump and 'SO_BINDTODEVICE' in pump
assert 'wg02::direct(stationNames[currentStation])' in app
assert 'opened && !singaporeStation[currentStation]' in app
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
print("PASS speaker-only, split socket binding, B Apply and preference persistence, read-only WG.01 profile and public continuity guards")
