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
