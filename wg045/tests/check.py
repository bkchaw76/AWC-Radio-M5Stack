"""Check the production wiring and the exact pinned dependency edit."""
from pathlib import Path
import ast
import sys
def src(name):
    return Path("src",name).read_text(encoding="utf8")
bt=src("BtManager.h")
main=src("main.cpp")
worker=main.split("if(radioHealth::quiet.load()){",1)[1].split("const size_t wire=pollRadio",1)[0]
assert all(x in worker for x in ("PageReserve::hold","pageBudget.load()","pageFloor.load()",
    "pageSession.load()==attempts","pageRevision.load()==stationRevision.load()",
    "requestedStation.load()==currentStation","!wifiLost.load()","radioHealth::stopQuiet(grant)","last+=held"))
assert all(x not in worker for x in ("finish(",".close(",".stop(","Serial."))
assert bt.index("reserve.plan(")<bt.index("radioHealth::requestQuiet(now,reserve.rate)")<bt.index("radioHealth::commitQuiet(")<bt.index("esp_a2d_source_connect(")
assert "r.teardown.pending" in bt and "p.poll(now,!r.drain," in bt
assert "reserve.cancelUnused()" in bt and "gate.acked && same" in bt
assert "[PAGE DECISION]" in bt and "guard.expired" in bt
assert "if(selected==SetupItem::Version)return;" in main
assert "WG.04.10" in src("SetupModel.h")
assert "firmwareVersion" in src("SetupPanel.h")
assert main.count("lanTrial.exchange(false)")==1
assert "if(radioBt::LanTrial::eligible(remote,workspace->singapore[currentStation],selected)" in main
assert "streamTarget.store(wg02::prefill(remote,RECOVERY_PREFILL))" in main
assert "s.budget.ready" in src("AlbumArtwork.h") and "if (job.safe()) requestChunk" in src("AlbumArtwork.h")
tree=ast.parse(Path("scripts/patch_audiotools.py").read_text(encoding="utf8"))
fn,=[f for f in tree.body if isinstance(f,ast.FunctionDef) and f.name=="patch_bit_vector"]
scope={}
exec(compile(ast.Module(body=[fn],type_ignores=[]),"bit-vector","exec"),scope)
original=Path(sys.argv[1]).read_text(encoding="utf8")
# PlatformIO may already have evaluated the dependency patch.
if "#include <iostream>" not in original:
    original=original.replace("#include <istream>\n#include <ostream>","#include <iostream>")
patched=scope["patch_bit_vector"](original)
assert original.count("#include <iostream>")==1
assert patched==original.replace("#include <iostream>","#include <istream>\n#include <ostream>")
assert patched==scope["patch_bit_vector"](patched)
print("PASS paging restore, eligibility wiring, version, LAN trial and include-only dependency edit")
