"""Check pinned host event observers before building and again on the linked image."""
import re
import sys
from pathlib import Path

def read(p):
    return Path(p).read_text(encoding="utf8")

bridge=read("src/BtTraceBridge.h")
bt=read("src/BtManager.h")
flags=read("platformio.ini")
wraps=re.findall(r"__wrap_(\w+)\(",bridge)
assert len(set(wraps))==23
for name in wraps:
    assert flags.count("--wrap="+name+"\n")==1
    assert bridge.count("__real_"+name+"(")==2
assert bt.index("p.checkPairKey(")<bt.index("prepareDial(r,now,candidate")
assert "if(r.dedicated)BTA_DmBondByTransport(p.current.id.bytes,1)" in bt
assert "else accepted=esp_a2d_source_connect" in bt
assert "BTA_DmBondCancel(p.current.id.bytes)" in bt
assert "e.detail.auth==0 && a.bonded==1" in bt
assert "r.lastDrop" not in bt+read("src/BtPairService.h")
assert not any(x in bridge for x in ("Serial.","malloc(","delay(","passkey","pin_code"))
assert 'firmwareVersion[]="WG.04.10"' in read("src/SetupModel.h")
if len(sys.argv)>1:
    symbols={line.split()[-1] for line in read(sys.argv[1]).splitlines() if line.strip()}
    for name in wraps:
        assert "__wrap_"+name in symbols and name in symbols,name
    for name in ("BTA_DmBondByTransport","BTA_DmBondCancel","BTM_GetSecurityFlags"):
        assert name in symbols,name
    print("PASS WG.04.8 final ELF bonding entry points and 23 observer pairs")
else:
    print("PASS WG.04.8 trace forwarding, peer bond guards and private diagnostics")
