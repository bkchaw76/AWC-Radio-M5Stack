"""Generate only the audited protocol core. No Arduino wrapper or stock netif."""
from pathlib import Path
import re
import subprocess
import sys

pin = "cfba91666590e86bd67842c71cedf9a423be823a"
repo = Path(sys.argv[1]).resolve()
assert subprocess.check_output(["git", "-C", str(repo), "rev-parse", "HEAD"], text=True).strip() == pin
assert not subprocess.check_output(["git", "-C", str(repo), "status", "--porcelain"])
src = repo / "src"
dst = Path(__file__).parent.parent / "src/wg/core"
ref = "crypto/refc/"
files = ["wireguard.c", "wireguard.h", "wireguard-platform.h", "crypto.c", "crypto.h"]
files += [ref+n+ext for n in ("blake2s", "x25519", "chacha20", "chacha20poly1305", "poly1305-donna") for ext in (".c", ".h")]
files += [ref+"poly1305-donna-32.h"]
assert not dst.exists()
for name in files:
    text = (src/name).read_text()
    assert not re.search(r"\b(?:malloc|calloc|realloc|free|mem_malloc|alloca|pbuf_alloc)\s*\(", text)
    path = dst/name
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(text)

def move(name, decl, local, member, count=1):
    # Replace the actual lvalue, including sizeof(array) and &object. Do
    # not rewrite struct members, comments on declarations, or other functions.
    path = dst/name
    text = path.read_text()
    assert text.count(decl) == count, (name, decl)
    pos = 0
    for _ in range(count):
        a = text.index(decl, pos)
        b = text.index("\n}", a)
        tail = text[a+len(decl):b]
        replacement = "(wg_work->"+member+")"
        tail, n = re.subn(r"(?<![.>])\b"+local+r"\b", replacement, tail)
        assert n, local
        text = text[:a]+tail+text[b:]
        pos = a+len(tail)
    path.write_text(text)

def edit(name, old, new):
    path = dst/name
    text = path.read_text()
    assert text.count(old) == 1, old
    path.write_text(text.replace(old, new))

x = ref+"x25519.c"
move(x, "fe xs[5];", "xs", "ladder")
edit(x, "limb_t accum[2*NLIMBS] = {0};", "limb_t *accum = wg_work->product;\n    memset(accum, 0, sizeof(wg_work->product));")
edit(x, "crypto_zero(xs, sizeof(xs));".replace("xs", "(wg_work->ladder)"),
     "crypto_zero(wg_work->ladder, sizeof(wg_work->ladder));\n    crypto_zero(wg_work->product, sizeof(wg_work->product));")
c = ref+"chacha20.c"
move(c, "uint32_t working_state[16];", "working_state", "chacha_words")
move(c, "uint8_t output[CHACHA20_BLOCK_SIZE];", "output", "stream")
a = ref+"chacha20poly1305.c"
move(a, "struct poly1305_context poly1305_state;", "poly1305_state", "poly", 2)
move(a, "struct chacha20_ctx chacha20_state;", "chacha20_state", "chacha", 2)
b = ref+"blake2s.c"
edit(b,"const uint8_t sigma[10][16]", "static const uint8_t sigma[10][16]")
edit(b,"uint32_t v[16], m[16];","uint32_t *v=wg_work->v, *m=wg_work->m;")
for array in ("v","m"):
    edit(b,"sizeof("+array+")","sizeof(wg_work->"+array+")")
move(b,"blake2s_ctx ctx;","ctx","oneshot")
w = "wireguard.c"
move(w,"wireguard_blake2s_ctx ctx;","ctx","hash",5)
move(w,"wireguard_blake2s_ctx tctx;","tctx","short_hash")
for k in ("ipad","opad"):
    move(w, "uint8_t k_"+k+"[WIREGUARD_BLAKE2S_BLOCK_SIZE];", "k_"+k, k)
move(w,"uint8_t tk[WIREGUARD_HASH_LEN];","tk","tk")
move(w,"uint8_t dh_calculation[WIREGUARD_PUBLIC_KEY_LEN];","dh_calculation","dh",4)
move(w,"uint8_t ephemeral_private[WIREGUARD_PUBLIC_KEY_LEN];","ephemeral_private","temporary")
move(w,"uint8_t preshared_key[WIREGUARD_SESSION_KEY_LEN];","preshared_key","secret")
move(w,"struct wireguard_keypair new_keypair;","new_keypair","next")
for name in [x,c,a,b,w]:
    path = dst/name
    path.write_text('#include "workspace.h"\n'+path.read_text())
print("PASS pinned, heap-free WireGuard core and typed external workspaces", pin)
