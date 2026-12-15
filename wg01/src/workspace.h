#pragma once
#include "wireguard.h"
#include "crypto.h"
#include "crypto/refc/poly1305-donna.h"
#include "crypto/refc/chacha20.h"

// One crypto owner (Arduino loop). Distinct fields for nested calls.
// Only the patched C translation units and the test harness touch this.
struct wg_workspace {
    uint32_t ladder[5][8];
    uint32_t product[16];
    uint32_t chacha_words[16];
    uint8_t stream[64];
    struct poly1305_context poly;
    struct chacha20_ctx chacha;
    blake2s_ctx hash, short_hash, oneshot;
    uint32_t v[16], m[16];
    uint8_t ipad[64], opad[64], tk[32];
    uint8_t dh[32], temporary[32], secret[32];
    struct wireguard_keypair next;
};
extern struct wg_workspace *wg_work;
