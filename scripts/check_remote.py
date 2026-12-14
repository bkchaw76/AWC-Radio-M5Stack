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
assert "mbedtls_ssl_handshake_step(&ssl)" in tls and "mbedtls_ssl_conf_curves(" in tls
assert "vTaskDelete(job.worker)" in tls and "vTaskDelete(nullptr)" not in tls
assert "if(!a.owns(p))" in policy and "wrongContext.store(true)" in policy
assert set(re.findall(r"MBEDTLS_TLS_([A-Z0-9_]+)", tls)) == {
    "ECDHE_ECDSA_WITH_AES_128_GCM_SHA256", "ECDHE_ECDSA_WITH_AES_256_GCM_SHA384",
    "ECDHE_RSA_WITH_AES_128_GCM_SHA256", "ECDHE_RSA_WITH_AES_256_GCM_SHA384"}
assert "MBEDTLS_SSL_VERIFY_REQUIRED" in tls and "mbedtls_ssl_conf_verify" in tls
assert "mbedtls_ssl_get_verify_result(&ssl)!=0" in tls
assert "MBEDTLS_X509_BADCERT_FUTURE" in tls and "MBEDTLS_X509_BADCERT_EXPIRED" in tls
assert "tlsHeap.owns(ssl.in_buf)" in tls and "tlsHeap.owns(ssl.out_buf)" in tls
assert "xPortInIsrContext()" in policy and "multi_heap_check(heap,false)" in policy
assert "MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT" in policy
assert all_remote.count("Serial.") == 1 and "Serial.write(" in tls
worker = tls[tls.index("void worker(void*)"):tls.index("bool Probe::reap()")]
assert not any(x in worker for x in ("Serial", "printf", ".print(", "char line["))
assert tls.index("uxTaskGetStackHighWaterMark(job.worker)") < tls.index("vTaskDelete(job.worker)")
assert 'xTaskCreatePinnedToCore(worker,"awc-test",taskBytes,nullptr,tskIDLE_PRIORITY,' in tls
assert "&job.worker,1)==pdPASS" in tls
assert "probe.timing.complete(" in worker and "probe.input.clear()" in worker
assert "pending.print(*out)" in tls and "out->publishEvent()" in tls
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
    # In Arduino 2.0.17 libmbedtls.a is the ESP support library (including
    # the unused certificate bundle). The TLS protocol is in libmbedtls_2.a.
    for lib in ("libmbedtls_2.a", "libmbedx509.a", "libmbedcrypto.a"):
        lines = refs(lib)
        for name in symbols:
            callers = [s for s in lines if s.endswith(" "+name)]
            assert callers, (lib, name)
            if lib == "libmbedtls_2.a":
                assert any("ssl_tls.c.obj" in s for s in callers), (lib, name)
        for line in lines:
            if not line.strip():
                continue
            assert line.split()[-1] not in {"calloc", "free", "malloc", "realloc"}, line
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
        # Resolve direct Xtensa CALLn targets and long-call L32R literals
        # in the actual SDK routines. Symbol presence alone cannot prove wrapping.
        table = {s.name: s for s in elf.get_section_by_name(".symtab").iter_symbols()
                 if s.entry.st_shndx != "SHN_UNDEF"}
        def references(function):
            fn = table[function]
            sec = elf.get_section(fn["st_shndx"])
            data = sec.data()
            offset = fn["st_value"] - sec["sh_addr"]
            targets = []
            pos = offset
            while pos+3 <= offset+fn["st_size"]:
                pc = sec["sh_addr"] + pos
                op = int.from_bytes(data[pos:pos+3], "little")
                if op & 15 == 5:  # signed, word-scaled CALLn displacement
                    disp = (op >> 6) - (0x40000 if op & 0x800000 else 0)
                    targets.append((pc & ~3) + 4 + 4*disp)
                elif op & 15 == 1:  # L32R, backward word offset
                    lit = ((pc+3) & ~3) + 4*((op >> 8)-65536) - sec["sh_addr"]
                    if 0 <= lit <= len(data)-4:
                        targets.append(int.from_bytes(data[lit:lit+4], "little"))
                pos += 2 if 8 <= (op & 15) <= 13 else 3
            return targets
        setup = references("mbedtls_ssl_setup")
        teardown = references("mbedtls_ssl_free")
        for name, targets in zip(symbols, (setup, teardown)):
            assert table["__wrap_"+name]["st_value"] in targets, (name, "missing redirection")
            assert table[name]["st_value"] not in setup+teardown, (name, "direct SDK call")
    print("PASS SDK references and linked TLS buffer allocation/free redirection")
