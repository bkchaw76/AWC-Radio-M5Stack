"""Prepare, validate and install the one-component Core2 SDK overlay in CI."""
import hashlib
import os
from pathlib import Path
import shutil
import subprocess
import sys

SDK = Path.home() / ".platformio/packages/framework-arduinoespressif32/tools/sdk/esp32"
OUT = Path("bt-sdk")
HEADER = "dio_qspi/include/sdkconfig.h"
LIB = "lib/libbt.a"
OPTION = "CONFIG_BT_ALLOCATION_FROM_SPIRAM_FIRST"
STOCK = {
    "sdkconfig": "a4fe490abd8cd6447874edd79bde1e78d9630af7845bd53f70440a56b3504907",
    HEADER: "0c59411564977afd6dd8f0175d018309608c95c0d1a3ad34d02bd93ab67bde3d",
    LIB: "d96f9d1c4f7e1c023d059ad1d4b7b2a69bcaab0fb6b2ac7763ff867773e4c8e9",
    "ld/libbtdm_app.a": "981595473bda6953657f7504a6711d522fc112654759dd65bd9f9a07145b7078",
    "ld/sections.ld": "c80fe0d8a101e4912749d9fcd50d276f90657c439fec92a03c4c8749c831865f",
}
TOOL = Path.home() / ".platformio/packages/toolchain-xtensa-esp32/bin/xtensa-esp32-elf-"


def require(ok, message):
    if not ok:
        raise RuntimeError(message)


def sha(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def stock():
    for name, digest in STOCK.items():
        require(sha(SDK / name) == digest, "Unexpected stock SDK file " + name)


def configuration():
    # The SDK's top-level config and its board-specific header differ in flash
    # mode in the original package. Preserve each independently byte-for-byte.
    config = (SDK / "sdkconfig").read_text()
    header = (SDK / HEADER).read_text()
    old = "# " + OPTION + " is not set"
    require(config.count(old) == 1 and OPTION not in header, "Expected stock allocation policy")
    return {"sdkconfig": config.replace(old, OPTION + "=y"),
            "sdkconfig.h": header + "\n#define " + OPTION + " 1\n"}


def prepare():
    stock()
    OUT.mkdir(exist_ok=True)
    for name, content in configuration().items():
        (OUT / name).write_text(content)


def tool(name, *args):
    return subprocess.check_output([str(TOOL) + name, *args])


def install():
    stock()
    for name, content in configuration().items():
        require((OUT / name).read_bytes() == content.encode(), "Configuration drift: " + name)
    archive = OUT / "libbt.a"
    original = SDK / LIB
    require(sha(archive) != sha(original), "Stock Bluetooth library")
    members = tool("ar", "t", archive).splitlines()
    require(len(members) == 356 and sorted(members) == sorted(tool("ar", "t", original).splitlines()),
            "Bluetooth component membership changed")
    require(tool("gcc", "-dumpfullversion").strip() == b"8.4.0", "Unexpected compiler")
    # Check real Xtensa relocations, not debug strings or an application macro.
    for unit in ("btm_main", "gatt_main", "sdp_main", "btc_a2dp_source"):
        obj = unit + ".c.obj"
        data = tool("ar", "p", archive, obj)
        for flag in (b"8.4.0", b"-mfix-esp32-psram-cache-issue", b"-Os", b"-fstack-protector"):
            require(flag in data, "Unexpected SDK compilation flags in " + obj)
        tmp = OUT / obj
        tmp.write_bytes(data)
        rel = tool("objdump", "-r", tmp)
        require(any(b"R_XTENSA_32" in line and b"heap_caps_malloc_prefer" in line
                    for line in rel.splitlines()), "No preferred allocator relocation in " + obj)
        print(obj, "-> heap_caps_malloc_prefer")
        tmp.unlink()
    # GitHub hosted runner only. Do not overwrite a developer's local SDK.
    require(os.environ.get("GITHUB_ACTIONS") == "true" and os.environ.get("AWC_RUNNER_TYPE") == "github-hosted",
            "Installation is restricted to the disposable hosted runner")
    for name in (LIB, HEADER, "sdkconfig"):
        shutil.copyfile(OUT / Path(name).name, SDK / name)
    print("SDK delta:", OPTION + "=y", "libbt.a", sha(archive))


def linked():
    from elftools.elf.elffile import ELFFile
    require(sha(SDK / LIB) == sha(OUT / "libbt.a"), "SDK replaced during build")
    with open(".pio/build/m5stack-core2/firmware.elf", "rb") as stream:
        elf = ELFFile(stream)
        symbols = elf.get_section_by_name(".symtab")
        def symbol(name):
            return symbols.get_symbol_by_name(name)[0]
        target = symbol("heap_caps_malloc_prefer")["st_value"]
        for name in ("btm_init", "btc_a2dp_source_startup"):
            fn = symbol(name)
            section = elf.get_section(fn["st_shndx"])
            data = section.data()
            start = fn["st_value"] - section["sh_addr"]
            # Xtensa long calls load the IRAM destination from a PC-relative
            # literal. Match the linked address in each actual host function.
            found = False
            for i in range(start, start + fn["st_size"] - 2):
                if data[i] & 15 != 1:
                    continue
                literal = ((i + 3) & ~3) + 4 * (int.from_bytes(data[i+1:i+3], "little") - 65536)
                if literal >= 0 and data[literal:literal+4] == target.to_bytes(4, "little"):
                    print(name, hex(fn["st_value"]), "-> heap_caps_malloc_prefer", hex(target))
                    found = True
                    break
            require(found, "Preferred allocator missing in linked " + name)
        end = symbol("_iram_end")["st_value"]
        require(end <= 0x400a0000 and symbol("mktime")["st_value"] >= 0x400d0000,
                "Unexpected code placement")
        print("IRAM headroom:", 0x400a0000 - end)


if __name__ == "__main__":
    {"prepare": prepare, "install": install, "linked": linked}[sys.argv[1]]()
