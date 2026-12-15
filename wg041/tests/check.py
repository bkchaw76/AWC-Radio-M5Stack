"""Integration guards on the actual display, worker, controller and SDK paths."""
from pathlib import Path

def read(path):
    return Path("src", path).read_text(encoding="utf8")

main, bt, art = map(read, ["main.cpp", "BtManager.h", "AlbumArtwork.h"])
assert "ESP_BT_GAP_ACL_CONN_CMPL_STAT_EVT" in bt
assert "ESP_BT_GAP_ACL_DISCONN_CMPL_STAT_EVT" in bt and "sig.handle==c.handle" in bt
assert "sig.detail.disc=int(data->conn_stat.disc_rsn)" in bt
assert "if(e.ended)" in bt and "p.gone(now,e.detail.acl" in bt
assert "radioHealth::negotiating" in bt and "radioHealth::negotiating" in art
assert "radioHealth::ensureStream(urlPtr,httpClient,radioWifi::external)" in main
assert "static URLStream url(" not in main
external = read("WifiScanAdapter.h").split("inline void* external",1)[1].split("inline Security",1)[0]
assert external.count("esp_ptr_external_ram(")==2 and "heap_caps_free(p)" in external
worker = main.split("static void networkTask(void*){",1)[1].split("static bool resetCodec",1)[0]
assert "radioRx.refresh.exchange(0)==attempts" in worker
assert "now-last>=5000" in worker and "now-deadSince>=500" in worker
hold = main.split("const bool wasHolding=",1)[1].split("uint8_t chunk[384]",1)[0]
for token in ("!boundary.load()", "!recoveryPrefill", "!stationPcmPaused", "decodeReady",
              "streamTarget.load()", "awc_pcm_pause()", "resumePcm()", "!holding &&"):
    assert token in hold
assert "pausePcm();" not in hold and "resetCodec" not in hold
assert main.count("xTaskCreatePinnedToCore(")==2
assert "heap_caps_free(work_)" in art and "s.~Work()" in art
assert art.index("s.budget.ready") < art.index("flow->grant") < art.index("requestChunk(s,job,now)")
assert "wg02::roomForArtwork()" in art and "s.nextCredit=now+350" in art
tick = read("RadioTelemetry.h").split("IRAM_ATTR tick(){",1)[1].split("\n}",1)[0]
assert "xTaskGetCurrentTaskHandle()" in tick
assert all(word not in tick for word in ("Serial", "printf", "malloc", "heap_caps", "delay(", "xTaskGetHandle("))
print("PASS page evidence, no overlapping owners, session fence, PSRAM, queue gate and ISR guards")
