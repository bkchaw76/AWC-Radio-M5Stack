"""Verify WG.04 wiring at source level, including the exact dependency hooks."""
from pathlib import Path
import sys

def read(name):
    return Path(name).read_text(encoding="utf8")

main = read("src/main.cpp")
bt = read("src/BtManager.h")
ui = read("src/SetupPanel.h")
patch = read("scripts/patch_audiotools.py")
gm = read("src/BtMenu.h")
view = read("src/NowPlaying.cpp")
assert 'radioBt::input(a,c,b,back)' in main and 'radioBt::disable()' in main
assert 'panel.devices(*bluetooth)' in main and 'bluetoothIcon(*view,request,false)' in view
assert 'Bluetooth (on)' in ui and 'Bluetooth (off)' in ui and 'fitted(receiver' in ui
assert 'if(linked && s.enabled)label(s.status,p.current)' in gm
assert 'radioBt::connected()?2u' in view
assert 'VAPPEBY' not in bt+main+ui+gm and 'ESP.restart(' not in bt+main
assert 'WiFi.setSleep(false)' not in bt+main and 'esp_wifi_get_ps(&ps)' in bt
assert 'controller_mem_release' not in bt and 'esp_bt_controller_deinit' not in bt
assert 'radioWifi::external(sizeof(Runtime))' in bt and 'putBytes("devices"' in bt
assert 'esp_bt_gap_remove_bond_device' in bt and 'ESP_BT_GAP_REMOVE_BOND_DEV_COMPLETE_EVT' in bt
assert bt.count('esp_bt_gap_start_discovery(')==1 and bt.count('esp_a2d_source_connect(')==1
assert 'cfg.delay_ms=0;' in bt and 'cfg.tx_write_timeout_ms=1000;' in bt
assert 'cfg.wait_for_connection=false' in bt and 'cfg.auto_reconnect=false' in bt
assert 'if(!r.startup && (p.saved.enabled || p.erase.valid())' in bt
assert 'p.handoff(connectedNow,started)' in bt
assert 'return active() && connectedNow && started;' in read("src/BtDevices.h")
assert 'cfg.mode != TX_MODE && !a2dp_buffer.resize' in patch
assert 'a2dp_buffer{0' in patch and 'A2DP_BUFFER_SIZE * A2DP_BUFFER_COUNT == 15360' in patch
assert 'speakerPcm.end();' in main and 'captureNowPlayingPcm(data, consumed' in main
assert 'mediaStarted(readMedia(),link.connectionGeneration)' in main
assert 'sleep' in main and 'url.setPowerSave(true)' in main
assert 'radioBt::event(report)' in main and 'radioBt::diagnostics(report)' in main
callbacks=bt.split('bool awcGap(',1)[1].split('static void launch',1)[0]
for forbidden in ('Serial.', 'Preferences ', 'delay(', 'putBytes(', 'malloc('):
    assert forbidden not in callbacks
if len(sys.argv)>1:
    src=read(sys.argv[1])
    assert 'esp_bt_gap_start_discovery(' not in src and 'esp_a2d_connect(peer_bd_addr)' not in src
    assert 'if (!awcLink(event,awc)) return;' in src and 'if (awcGap(event,param)) return;' in src
    assert src.index('esp_a2d_register_callback(')<src.index('esp_a2d_source_init(')
print('PASS WG.04 single connection owner, gated handoff, PSRAM, persistent devices and unchanged public audio')
