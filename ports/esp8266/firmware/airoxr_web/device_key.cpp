// SPDX-License-Identifier: Apache-2.0
// The board's ECDSA P-256 identity for the relay. Generated once on the board
// (hardware RNG -> HMAC-DRBG), kept in the config sector; the private half
// never leaves the board. Signing is deterministic (RFC 6979).
//
// BearSSL's EC code needs more stack than the 4 KB loop stack, so both
// operations run on the core's second (BearSSL) stack through a thunk.
// os.h must come first: StackThunk.h assumes <stdint.h> is already included,
// so this order is kept out of clang-format's include sorting.
// clang-format off
#include "os.h"
#include <StackThunk.h>
#include <bearssl/bearssl.h>
// clang-format on

namespace {

// Work area for the thunked call (globals: the thunk passes no pointers we own).
struct KeyWork {
    uint8_t seed[48];
    uint8_t priv[32];
    uint8_t pub[65];
    uint8_t hash[32];
    uint8_t sig[64];
};
KeyWork g_w;

void wipe(void* p, size_t n) {
    volatile uint8_t* b = static_cast<volatile uint8_t*>(p);
    while (n-- > 0) {
        *b++ = 0;
    }
}

}  // namespace

// The P-256 group order n, big-endian. Our own RAM copy: in this core's BearSSL
// br_ec_keygen() reads the order from flash one byte at a time, which the
// ESP8266 cannot do (LoadStoreError), so we pick the scalar ourselves.
static const uint8_t kP256Order[32] = {
    0xFF, 0xFF, 0xFF, 0xFF, 0x00, 0x00, 0x00, 0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
    0xBC, 0xE6, 0xFA, 0xAD, 0xA7, 0x17, 0x9E, 0x84, 0xF3, 0xB9, 0xCA, 0xC2, 0xFC, 0x63, 0x25, 0x51};

static bool valid_scalar(const uint8_t x[32]) {  // 0 < x < n
    bool nonzero = false;
    for (size_t i = 0; i < 32; ++i) {
        nonzero = nonzero || x[i] != 0;
    }
    return nonzero && memcmp(x, kP256Order, 32) < 0;
}

// op 0: generate a key from g_w.seed into g_w.priv/pub; op 1: sign g_w.hash with g_w.priv.
extern "C" bool airoxr_key_op(int op) {
    const br_ec_impl* ec = br_ec_get_default();
    br_ec_private_key sk;
    sk.curve = BR_EC_secp256r1;
    sk.x = g_w.priv;
    sk.xlen = 32;
    if (op == 0) {
        br_hmac_drbg_context rng;
        br_hmac_drbg_init(&rng, &br_sha256_vtable, g_w.seed, sizeof g_w.seed);
        bool ok = false;
        for (int tries = 0; tries < 8 && !ok; ++tries) {  // a retry is needed with odds ~2^-32
            br_hmac_drbg_generate(&rng, g_w.priv, 32);
            ok = valid_scalar(g_w.priv);
        }
        uint8_t pbuf[BR_EC_KBUF_PUB_MAX_SIZE];
        ok = ok && br_ec_compute_pub(ec, nullptr, pbuf, &sk) == 65;
        if (ok) {
            memcpy(g_w.pub, pbuf, 65);
        }
        wipe(&rng, sizeof rng);
        return ok;
    }
    return br_ecdsa_sign_raw_get_default()(ec, &br_sha256_vtable, g_w.hash, &sk, g_w.sig) == 64;
}
make_stack_thunk(airoxr_key_op);
extern "C" bool thunk_airoxr_key_op(int op);

namespace os {

bool key_ensure() {
    Config& c = config();
    if (c.key_valid == 1) {
        return true;
    }
    // ESP8266 hardware RNG (best with the radio on, which it is by now) plus timing.
    for (size_t i = 0; i < sizeof g_w.seed; i += 4) {
        const uint32_t r = ESP.random() ^ micros();
        memcpy(g_w.seed + i, &r, 4);
        delayMicroseconds(37);
    }
    stack_thunk_add_ref();
    const bool ok = thunk_airoxr_key_op(0);
    stack_thunk_del_ref();
    wipe(g_w.seed, sizeof g_w.seed);
    if (!ok) {
        wipe(&g_w, sizeof g_w);
        logf("key: generation FAILED");
        return false;
    }
    memcpy(c.key_priv, g_w.priv, 32);
    memcpy(c.key_pub, g_w.pub, 65);
    c.key_valid = 1;
    wipe(&g_w, sizeof g_w);
    const bool saved = config_save();
    logf("key: new ECDSA P-256 key generated%s; run 'key' to see the public half",
         saved ? "" : " (save FAILED)");
    return saved;
}

bool key_sign(const uint8_t* msg, size_t n, uint8_t sig[64]) {
    const Config& c = config();
    if (c.key_valid != 1) {
        return false;
    }
    br_sha256_context h;
    br_sha256_init(&h);
    br_sha256_update(&h, msg, n);
    br_sha256_out(&h, g_w.hash);
    memcpy(g_w.priv, c.key_priv, 32);
    stack_thunk_add_ref();
    const bool ok = thunk_airoxr_key_op(1);
    stack_thunk_del_ref();
    if (ok) {
        memcpy(sig, g_w.sig, 64);
    }
    wipe(&g_w, sizeof g_w);
    return ok;
}

}  // namespace os
