"""Audit the production adapter and transformed pinned Bluetooth source."""
from pathlib import Path
import sys,runpy
def read(p):
    return Path(p).read_text(encoding="utf8")
bt=read("src/BtManager.h")
main=read("src/main.cpp")
bridge=read("src/BtPairBridge.h")
service=read("src/BtPairService.h")
store=read("src/BtJournal.h")
dialogs=read("src/BtDialogs.h")
assert bt.index("set_ssp_enabled(true)")<bt.index("a2dpPtr->begin(cfg)")
for event in ("PIN_REQ","KEY_REQ","KEY_NOTIF","CFM_REQ","AUTH_CMPL"):
    assert "ESP_BT_GAP_"+event+"_EVT" in bt
assert "ESP_BT_IO_CAP_IO" in read(sys.argv[1])
patch=runpy.run_path("scripts/bt_devices.py")["patch"]
actual=patch(read(sys.argv[1]))
assert "if (awcGap(event,param)) return;" in actual
for fragment in ("esp_bt_gap_ssp_confirm_reply(", "esp_bt_gap_pin_reply(", "key_notif.passkey","cfm_req.num_val"):
    assert fragment not in actual
assert "if (esp_bt_gap_set_security_param(" in actual
assert "__wrap_BTA_DmConfirm" in bridge and "pairingGate.consume(now)" in bridge
assert "__wrap_A2D_FindService" in bridge and "cb(found,service)" in bridge
assert "esp_bt_gap_get_remote_services(" not in bt+service+bridge
assert "pairingGate.begin(p.attempts)" in bt and "pairingGate.close()" in bt
assert "esp_bt_gap_get_bond_device_list" in service
assert "wifiPrivacy.protect(true,touching,touchTrace)" in main
assert main.index("radioBt::pairInput(")<main.index("touchTrace.sample(")
assert "r.paintedPrompt.load()!=e.shown" in service and "e.released" in service
assert "%06u" in dialogs and "Reject" in dialogs and "Accept matching codes" in dialogs
assert "radioBt::serviceLog()" in main.split("static void stationDisplayTask(void*){")[1].split("static void changeStation")[0]
assert "writeDisplayRecord" in store and "readDisplayCache" in store
assert not any(word in store for word in ("number","digits","passkey","Editor","Challenge","Serial."))
assert not any(word in bridge+service for word in ("Serial.","NVS","printf","delay(","malloc("))
assert 'firmwareVersion[]="WG.04.10"' in read("src/SetupModel.h")
print("PASS WG.04.7 pinned SSP configuration, authentication routing, display ownership and private input")
