"""Check that the tested timing helpers drive the real transport and policy."""
from pathlib import Path
def source(p):
    return Path("src",p).read_text(encoding="utf8")
bt=source("BtManager.h")
main=source("main.cpp")
timing=source("PageTiming.h")
assert "WG.04.10" in source("SetupModel.h")
assert "radioWifi::external(sizeof(RadioWorkspace))" in main and "DeliveryWatch delivery;" in main
assert main.index("radioHealth::acknowledge(grant,h)") < main.index("delivery.hold(grant,") < main.index("delivery.resume(")
assert main.index("delivery.resume(") < main.index("singaporeMetadata->strip(chunk,wire,h)") < main.index("delivery.observe(")
assert "beforePublish,n,radioRx.raw.load()+wire" in main
assert "gate.stop(id,millis(),nt.load())" in main and "gate.commit(id,millis()" in main
assert "p.target.id!=r.preparingPeer" in bt and "p.retryAt,fill,latency,blocked" in bt
assert bt.index("r.retryGate.defer(")<bt.index("reserve.plan(")<bt.index("r.page.wait(")
assert bt.index("prepareDial(r,now,candidate")<bt.index("p.poll(now,!r.drain,")
assert bt.count("esp_a2d_source_connect(")==1
assert "counts.finish(true,false)" in bt.split("if(handoff && !r.mediaReady)")[1]
assert all(tag in bt.split("static bool event(")[1] for tag in
           ("[PAGE TCP]", "[PAGE TOTAL]", "[PAGE STARTED]", "[PAGE RETRY]", "[PAGE PREP]"))
for block in (timing,bt.split("static bool prepareDial(")[1].split("static void perform(")[0]):
    assert not any(x in block for x in ("delay(", "vTaskDelay(", "malloc(", "Serial.", "esp_coex_"))
print("PASS WG.04.6 production wiring, sole dial, AAC byte accounting and deferred telemetry")
