"""Stage A source and linked-library gates. No requests or credential values."""
from pathlib import Path
import hashlib
import re
import subprocess
import sys

src = Path("src")
tls = (src/"RemoteTls.cpp").read_text()
policy = (src/"RemoteArena.h").read_text()
http = (src/"RemoteHttp.h").read_text()
root = (src/"RemoteRoot.h").read_text()
der = bytes.fromhex("".join(re.findall(r"0x([0-9a-f]{2})", root)))
assert hashlib.sha256(der).hexdigest() == "96bcec06264976f37460779acf28c5a7cfe8a3c0aae11a8ffcee05c0bddf08c6"
all_remote = "\n".join(p.read_text() for p in src.glob("Remote*"))
for token in ("setInsecure", "VERIFY_NONE", "VERIFY_OPTIONAL", "URLStream",
              "mbedtls_platform_set_calloc_free", "WiFi.begin", "ESP.restart"):
    assert token not in all_remote, token
assert http.count("GET /api/stations HTTP/1.1") == 1
assert "Host: radio.jdemak.com" in http and "Authorization: Basic " in http
assert tls.index("Result r=authenticate()") < tls.index("request.make(")
assert "mbedtls_ssl_set_hostname(&ssl,host)" in tls
assert "MBEDTLS_SSL_VERIFY_REQUIRED" in tls and "mbedtls_ssl_conf_verify" in tls
assert "mbedtls_ssl_get_verify_result(&ssl)!=0" in tls
assert "MBEDTLS_X509_BADCERT_FUTURE" in tls and "MBEDTLS_X509_BADCERT_EXPIRED" in tls
assert "tlsHeap.owns(ssl.in_buf)" in tls and "tlsHeap.owns(ssl.out_buf)" in tls
assert "xPortInIsrContext()" in policy and "multi_heap_check(heap,false)" in policy
assert "MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT" in policy
assert all_remote.count("Serial.") == 1 and "Serial.write(" in tls
assert "wifiPrivacy.protect(managerVisible" in (src/"main.cpp").read_text()
assert "awc-remote" in (src/"RemoteStore.h").read_text()
symbols = ("mbedtls_calloc", "mbedtls_free")
for name in symbols:
    assert "--wrap="+name in Path("platformio.ini").read_text()
    assert "__wrap_"+name in policy and "__real_"+name in policy
print("PASS Stage A source policy and ISRG Root X1 digest")

if sys.argv[1:] == ["linked"]:
    from elftools.elf.elffile import ELFFile
    packages = Path.home()/".platformio/packages"
    nm = packages/"toolchain-xtensa-esp32/bin/xtensa-esp32-elf-nm"
    sdk = packages/"framework-arduinoespressif32/tools/sdk/esp32/lib"
    def refs(lib):
        return subprocess.check_output([nm, "-A", "-u", sdk/lib], text=True).splitlines()
    # GNU --wrap intercepts undefined references across objects only. Reject a
    # switch to SDK-private allocator macros in any of the three TLS libraries.
    for lib in ("libmbedtls.a", "libmbedx509.a", "libmbedcrypto.a"):
        lines = refs(lib)
        for name in symbols:
            callers = [s for s in lines if s.endswith(" "+name)]
            assert callers, (lib, name)
            if lib == "libmbedtls.a":
                assert any("ssl_tls.c.obj" in s for s in callers), (lib, name)
        for line in lines:
            if "esp_mbedtls_mem_" in line:
                assert "platform.c.obj" in line, line
    with Path(".pio/build/m5stack-core2/firmware.elf").open("rb") as image:
        elf = ELFFile(image)
        names = {s.name for s in elf.get_section_by_name(".symtab").iter_symbols()
                 if s.entry.st_shndx != "SHN_UNDEF"}
        for name in symbols:
            assert name in names and "__wrap_"+name in names, name
        for name in ("mbedtls_ssl_conf_verify", "mbedtls_ssl_set_hostname",
                     "mbedtls_ssl_get_verify_result", "multi_heap_register"):
            assert name in names, name
    print("PASS SDK allocation references and linked TLS symbols. Verify [TLS] on hardware.")
