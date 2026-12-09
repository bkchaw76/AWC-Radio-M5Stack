from pathlib import Path
Import("env")
root = Path(env.subst("$PROJECT_LIBDEPS_DIR")) / env.subst("$PIOENV")
matches = list(root.glob("*/src/AudioTools/Communication/HTTP/HttpRequest.h"))
if len(matches) != 1:
    raise RuntimeError(f"Expected one AudioTools HttpRequest.h, found {matches}")
p = matches[0]
s = p.read_text()
old = "request_header.put(HOST_C, host_name);"
new = """char awc_host[256];
    snprintf(awc_host, sizeof(awc_host), "%s:%d", host_name, (int)url.port());
    request_header.put(HOST_C, awc_host);"""
if new not in s:
    if s.count(old) != 1:
        raise RuntimeError("AudioTools Host patch target changed")
    p.write_text(s.replace(old, new))
print("AWC: AudioTools Host header port patch applied")

# Restartable shutdown for pinned ESP32-A2DP v1.8.7: deinit without releasing Classic BT.
def replace_once(s, old, new):
    if new in s:
        return s
    if s.count(old) != 1:
        raise RuntimeError("AWC BT patch target changed: " + old)
    return s.replace(old, new)
matches = list(root.glob("*/src/BluetoothA2DPCommon.cpp"))
if len(matches) != 1:
    raise RuntimeError("Expected one BluetoothA2DPCommon.cpp")
p = matches[0]
s = p.read_text()
s = replace_once(s, "  clean_last_connection();\n  log_free_heap();", "  if (release_memory) clean_last_connection();\n  log_free_heap();")
s = replace_once(s, '  if (release_memory) {\n    ESP_LOGI(BT_AV_TAG, "disable bluetooth");', '  {\n    ESP_LOGI(BT_AV_TAG, "disable bluetooth");')
s = replace_once(s, '    // after a release memory - a restart will not be possible', '    if (release_memory) {\n    // after a release memory - a restart will not be possible')
s = replace_once(s, '    is_start_disabled = true;\n  }', '    is_start_disabled = true;\n    }\n  }')
p.write_text(s)
matches = list(root.glob("*/src/BluetoothA2DPSource.cpp"))
if len(matches) != 1:
    raise RuntimeError("Expected one BluetoothA2DPSource.cpp")
p = matches[0]
s = p.read_text()
s = replace_once(s, "      connection_state = a2d->conn_stat.state;", '      if (a2d->conn_stat.state == ESP_A2D_CONNECTION_STATE_DISCONNECTED) ESP_LOGW(BT_AV_TAG, "AWC disconnect reason=%d", (int)a2d->conn_stat.disc_rsn);\n      connection_state = a2d->conn_stat.state;')
p.write_text(s)
print("AWC: restartable Bluetooth shutdown and reason logging applied")

