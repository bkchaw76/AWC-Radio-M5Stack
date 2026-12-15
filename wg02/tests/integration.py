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
assert 'wg02::tap(' in app and 'M5.Touch.getDetail(0).wasPressed()' in app
assert '44,22,11' in ui and 'on?133:111' in ui and 'wgState!=lastState' in ui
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
print("PASS speaker-only, split socket binding, switch persistence, read-only WG.01 profile and public continuity guards")
