"""Fail closed on drift in the Arduino-ESP32 2.0.17 Wi-Fi entry points."""
from pathlib import Path
import subprocess
import sys

symbols = ("_ZN13WiFiScanClass9_scanDoneEv", "_ZN12WiFiSTAClass5beginEv")
packages = Path.home()/".platformio/packages"
src = packages/"framework-arduinoespressif32/libraries/WiFi/src"
if len(sys.argv) == 2 and sys.argv[1] == "linked":
    from elftools.elf.elffile import ELFFile
    build = Path(".pio/build/m5stack-core2")
    nm = packages/"toolchain-xtensa-esp32/bin/xtensa-esp32-elf-nm"
    archive, = build.glob("lib*/libWiFi.a")
    references = subprocess.check_output([nm, "-A", "-u", archive], text=True)
    with (build/"firmware.elf").open("rb") as f:
        image = ELFFile(f)
        names = {s.name for s in image.get_section_by_name(".symtab").iter_symbols()}
        for symbol in symbols:
            assert any("WiFiGeneric.cpp.o" in line and line.endswith(" "+symbol)
                       for line in references.splitlines()), symbol
            assert "__wrap_"+symbol in names and symbol not in names, symbol
    print("PASS Arduino implicit scan allocation and first automatic retry excluded from ELF")
else:
    generic = (src/"WiFiGeneric.cpp").read_text()
    scan = (src/"WiFiScan.cpp").read_text()
    sta = (src/"WiFiSTA.cpp").read_text()
    assert generic.count("WiFiScanClass::_scanDone();") == 1
    assert generic.count("WiFi.begin();") == 1 and "else if(first_connect)" in generic
    assert generic.index("WiFiScanClass::_scanDone();") < generic.index("entry.scb(event)")
    assert "new wifi_ap_record_t[WiFiScanClass::_scanCount]" in scan
    assert "wl_status_t WiFiSTAClass::begin()" in sta
    assert "3.20017.241212+sha.dcc1105b" in Path("platformio.ini").read_text()
    app = "\n".join(p.read_text() for p in Path("src").glob("*") if p.suffix in {".h",".cpp"})
    assert "WiFi.scanNetworks(" not in app and "WiFi.reconnect(" not in app
    assert app.count("esp_wifi_scan_get_ap_records(")==1
    assert app.count("esp_wifi_scan_start(")==1
    assert "WiFi.setSleep(false)" not in app
    for symbol in symbols:
        assert "--wrap="+symbol in Path("platformio.ini").read_text()
        assert "__wrap_"+symbol in app
    print("PASS pinned Arduino Wi-Fi call sites and single scan-result consumer")
