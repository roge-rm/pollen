// SPDX-License-Identifier: GPL-3.0-or-later
// See irkey.h.
#include "irkey.h"
#include <string.h>
#include "irhost.h"

void irk_make_key(char out[IRK_KEY_LEN + 1], void (*rnd)(void *buf, size_t n))
{
    int k = 0;
    while (k < IRK_KEY_LEN) {
        uint8_t b[16];
        rnd(b, sizeof(b));
        // 5 bits each, and 31 is thrown away so every character is as likely.
        for (size_t i = 0; i < sizeof(b) && k < IRK_KEY_LEN; i++) {
            uint8_t v = b[i] & 31;
            if (v < IRK_ALPHABET_LEN) {
                out[k++] = IRK_ALPHABET[v];
            }
        }
        memset(b, 0, sizeof(b));
    }
    out[IRK_KEY_LEN] = 0;
}

bool irk_key_valid(const char *key)
{
    if (!key || strlen(key) != IRK_KEY_LEN) {
        return false;
    }
    for (int i = 0; i < IRK_KEY_LEN; i++) {
        if (!strchr(IRK_ALPHABET, key[i]) || !key[i]) {
            return false;
        }
    }
    return true;
}

static uint8_t upper(uint8_t c)
{
    return c >= 'a' && c <= 'z' ? (uint8_t)(c - 32) : c;
}

bool irk_key_match(const char *key, const uint8_t *got, size_t n)
{
    size_t len = strlen(key);
    if (n != len) {
        return false;
    }
    uint8_t diff = 0;
    for (size_t i = 0; i < len; i++) {
        diff |= (uint8_t)(upper((uint8_t)key[i]) ^ upper(got[i]));
    }
    return diff == 0;
}

static const char hexd[] = "0123456789ABCDEF";

void irk_fp_text(const uint8_t sha[32], char out[IRK_FP_TEXT])
{
    char *p = out;
    for (int i = 0; i < 32; i++) {
        *p++ = hexd[sha[i] >> 4];
        *p++ = hexd[sha[i] & 15];
        *p++ = i < 31 ? ':' : 0;
    }
}

void irk_fp_lines(const uint8_t sha[32], char out[4][IRK_FP_LINE])
{
    for (int l = 0; l < 4; l++) {
        char *p = out[l];
        for (int g = 0; g < 4; g++) {
            const uint8_t *b = sha + l * 8 + g * 2;
            *p++ = hexd[b[0] >> 4];
            *p++ = hexd[b[0] & 15];
            *p++ = hexd[b[1] >> 4];
            *p++ = hexd[b[1] & 15];
            *p++ = g < 3 ? ' ' : 0;
        }
    }
}

// --- Gate ---

void irk_gate_init(irk_gate *g)
{
    memset(g, 0, sizeof(*g));
    g->result = IRK_GATE_MORE;
}

static irk_gate_result decide(irk_gate *g, irk_gate_result r, uint8_t about)
{
    g->result = r;
    g->about = about;
    return r;
}

irk_gate_result irk_gate_feed(irk_gate *g, const char *key, const uint8_t *d, size_t n,
                              size_t *used)
{
    size_t i = 0;
    while (g->result == IRK_GATE_MORE && i < n) {
        if (g->hn < IRH_HDR) {
            uint8_t b = d[i++];
            g->hdr[g->hn++] = b;
            if (g->hn == 1 && b != IRH_MAGIC) {
                decide(g, IRK_GATE_NOT_KEY, 0);
            } else if (g->hn == 2 && b != IRH_KEY) {
                decide(g, IRK_GATE_NOT_KEY, b);
            } else if (g->hn == IRH_HDR) {
                g->len = (uint16_t)(g->hdr[2] | g->hdr[3] << 8);
                // A u8 length and at most 255 bytes of text.
                if (g->len < 1 || g->len > 1 + IRH_MAX_TEXT) {
                    decide(g, IRK_GATE_NOT_KEY, IRH_KEY);
                }
            }
            continue;
        }
        size_t k = n - i;
        if (k > (size_t)(g->len - g->got)) {
            k = g->len - g->got;
        }
        memcpy(g->payload + g->got, d + i, k);
        g->got = (uint16_t)(g->got + k);
        i += k;
        if (g->got == g->len) {
            if (g->payload[0] != g->len - 1) {
                decide(g, IRK_GATE_NOT_KEY, IRH_KEY);
            } else if (irk_key_match(key, g->payload + 1, g->payload[0])) {
                decide(g, IRK_GATE_OK, IRH_KEY);
            } else {
                decide(g, IRK_GATE_WRONG, IRH_KEY);
            }
            memset(g->payload, 0, sizeof(g->payload));
        }
    }
    *used = i;
    return g->result;
}

size_t irk_gate_reply(const irk_gate *g, uint8_t *out, size_t cap)
{
    switch (g->result) {
    case IRK_GATE_OK:
        return irh_build(out, cap, IRH_KEY_OK, NULL, 0);
    case IRK_GATE_WRONG:
        return irh_build_err(out, cap, IRH_ERR_BAD, IRH_KEY, "wrong key");
    case IRK_GATE_NOT_KEY:
        return irh_build_err(out, cap, IRH_ERR_BAD, g->about,
                             g->about == IRH_KEY ? "bad KEY" : "KEY first");
    default:
        return 0;
    }
}

size_t irk_gate_timeout_reply(uint8_t *out, size_t cap)
{
    return irh_build_err(out, cap, IRH_ERR_BAD, 0, "KEY first");
}

// --- Limiter ---

void irk_limit_init(irk_limiter *l)
{
    memset(l, 0, sizeof(*l));
}

static irk_limit_entry *find(irk_limiter *l, uint32_t addr)
{
    for (int i = 0; i < IRK_LIMIT_SLOTS; i++) {
        if (l->e[i].used && l->e[i].addr == addr) {
            return &l->e[i];
        }
    }
    return NULL;
}

static bool locked(const irk_limit_entry *e, uint64_t now_us)
{
    return e->until_us && now_us < e->until_us;
}

bool irk_limit_allowed(irk_limiter *l, uint32_t addr, uint64_t now_us)
{
    irk_limit_entry *e = find(l, addr);
    if (e) {
        return !locked(e, now_us);
    }
    for (int i = 0; i < IRK_LIMIT_SLOTS; i++) {
        if (!l->e[i].used || !locked(&l->e[i], now_us)) {
            return true;
        }
    }
    return false;
}

bool irk_limit_fail(irk_limiter *l, uint32_t addr, uint64_t now_us)
{
    irk_limit_entry *e = find(l, addr);
    if (!e) {
        // A free slot, else the unlocked one whose tries started longest ago.
        for (int i = 0; i < IRK_LIMIT_SLOTS; i++) {
            irk_limit_entry *c = &l->e[i];
            if (!c->used) {
                e = c;
                break;
            }
            if (!locked(c, now_us) && (!e || c->first_us < e->first_us)) {
                e = c;
            }
        }
        if (!e) {
            return false;
        }
        memset(e, 0, sizeof(*e));
        e->used = true;
        e->addr = addr;
    }
    if (locked(e, now_us)) {
        return false;
    }
    if (e->fails == 0 || now_us - e->first_us >= IRK_LIMIT_US) {
        e->fails = 0;
        e->first_us = now_us;
        e->until_us = 0;
    }
    if (++e->fails >= IRK_LIMIT_TRIES) {
        e->fails = 0;
        e->until_us = now_us + IRK_LIMIT_US;
        if (e->until_us == 0) {
            e->until_us = 1;
        }
        return true;
    }
    return false;
}

void irk_limit_ok(irk_limiter *l, uint32_t addr)
{
    irk_limit_entry *e = find(l, addr);
    if (e) {
        memset(e, 0, sizeof(*e));
    }
}
