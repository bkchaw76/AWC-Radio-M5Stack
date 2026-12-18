from pathlib import Path
import re
def read(p):
    return Path("src",p).read_text(encoding="utf8")
app=read("main.cpp")
panel=read("SetupPanel.h")
bt=read("BtManager.h")
assert "if(selected==SetupItem::Version)return;" in app
assert 'fitted(firmwareVersion,305,y,140,true)' in panel
assert 'setupUi::firmwareVersion' in app.split('Serial.printf("AudioTools AAC %s',1)[1].split(';',1)[0]
assert 'WG.04.' not in app and 'firmwareVersion[]="WG.04.10"' in read('SetupModel.h')
assert 'radioWifi::external(sizeof(RadioWorkspace))' in app
assert 'static setupUi::Panel panel' not in app and 'static TouchTrace touchTrace' not in app
assert "if(workspace)workspace->trace.finishPoll()" in app
assert "pageBudget.load()" in app and "pageFloor.load()" in app
assert 'reserve.plan(' in bt and 'reserve.resume(' in bt and 'teardown.wait(' in bt
assert 'p.poll(now,!r.drain,' in bt
assert 'rf_api=not_called' in bt and 'radioHealth::requestQuiet(now,reserve.rate)' in bt
assert app.count("lanTrial.exchange(false)")==1
assert "selected=false;" in app and "LanTrial::eligible" in app
assert 'phase' in bt and 'esp_wifi_set_ps' not in bt
assert read("AlbumArtwork.h").count("flow->pollDelay(")==1
print("PASS WG.04.4 version identity, inert B, PSRAM, handoff, RF and trial wiring")
