"""Instrument only the disposable runner's pinned Arduino SD driver."""
from pathlib import Path

path = Path.home() / ".platformio/packages/framework-arduinoespressif32/libraries/SD/src/sd_diskio.cpp"
src = path.read_text()


def replace(old, new):
    global src
    if src.count(old) != 1:
        raise RuntimeError("Unexpected SD driver: " + old)
    src = src.replace(old, new)


anchor = "bool sdWait(uint8_t pdrv, int timeout)"
replace(anchor, """
// The display task owns the SD card. Never call display code from a transaction.
static int artDrive = -1;
static TaskHandle_t artOwner = nullptr;
static uint32_t artTick;
extern "C" int awcArtSD(bool active) {
    artOwner = active ? xTaskGetCurrentTaskHandle() : nullptr;
    artTick = millis();
    return artDrive;
}
static inline void artPause() {
    if (artOwner && millis() - artTick >= 3 && artOwner == xTaskGetCurrentTaskHandle()) {
        vTaskDelay(1);
        artTick = millis();
    }
}

""" + anchor)
for transfer, cond in [("resp = s_cards[pdrv]->spi", "resp == 0x00"),
                       ("token = card->spi", "token == 0xFF")]:
    call = transfer + "->transfer(0xFF);\n    } while (" + cond
    replace(call, "artPause();\n        " + call)
end = "card->sectors = sdGetSectorsCount(pdrv);\n    return true;\n}\n\nuint32_t sdcard_num_sectors"
replace(end, "if (strcmp(path, \"/sd\") == 0) artDrive = pdrv;\n    " + end)
path.write_text(src)
