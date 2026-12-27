// SPDX-License-Identifier: GPL-3.0-or-later
// The IR host link on Wi-Fi (irkey.c): the IR key, fingerprint text, the
// KEY-first gate, the wrong-key limiter and fixtures/irhost/tcp-key.hex.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "check.h"
#include "irhost.h"
#include "irkey.h"

#define SEC 1000000ull

// Random bytes from a fixed list, then from an LCG.
static const uint8_t *rnd_src;
static size_t rnd_len, rnd_pos;
static uint32_t rnd_lcg = 1;

static void rnd(void *buf, size_t n)
{
    uint8_t *b = buf;
    for (size_t i = 0; i < n; i++) {
        rnd_lcg = rnd_lcg * 1103515245u + 12345u;
        b[i] = rnd_pos < rnd_len ? rnd_src[rnd_pos++] : (uint8_t)(rnd_lcg >> 16);
    }
}

static void test_key(void)
{
    CHECK_EQ(strlen(IRK_ALPHABET), IRK_ALPHABET_LEN);
    // Nothing that reads as another character.
    CHECK(strpbrk(IRK_ALPHABET, "01ILO") == NULL);
    // 31 (0x1F) is skipped; the top bits are ignored.
    static const uint8_t src[] = {0x00, 0x1F, 0xFF, 0x1E, 0x20, 0x08, 0x3F, 0x09, 0x10, 0x07, 0x41};
    rnd_src = src;
    rnd_len = sizeof(src);
    rnd_pos = 0;
    char k[IRK_KEY_LEN + 1];
    irk_make_key(k, rnd);
    CHECK(strcmp(k, "2Z2ABJ93") == 0);
    CHECK(irk_key_valid(k));
    // Every character comes up, none outside the alphabet.
    rnd_len = 0;
    int seen[IRK_ALPHABET_LEN] = {0};
    for (int i = 0; i < 64; i++) {
        irk_make_key(k, rnd);
        CHECK(irk_key_valid(k));
        for (int j = 0; j < IRK_KEY_LEN; j++) {
            seen[strchr(IRK_ALPHABET, k[j]) - IRK_ALPHABET]++;
        }
    }
    int all = 1;
    for (int i = 0; i < IRK_ALPHABET_LEN; i++) {
        all &= seen[i] > 0;
    }
    CHECK(all);
    CHECK(!irk_key_valid("2Z2ABK9"));
    CHECK(!irk_key_valid("2Z2ABK9J2"));
    CHECK(!irk_key_valid("2Z2ABK0J"));
    CHECK(!irk_key_valid("2z2ABK9J"));
    CHECK(!irk_key_valid(NULL));
    CHECK(irk_key_match("2Z2ABK9J", (const uint8_t *)"2Z2ABK9J", 8));
    CHECK(irk_key_match("2Z2ABK9J", (const uint8_t *)"2z2abk9j", 8));
    CHECK(!irk_key_match("2Z2ABK9J", (const uint8_t *)"2Z2ABK9K", 8));
    CHECK(!irk_key_match("2Z2ABK9J", (const uint8_t *)"2Z2ABK9", 7));
    CHECK(!irk_key_match("2Z2ABK9J", (const uint8_t *)"2Z2ABK9JX", 9));
    CHECK(!irk_key_match("2Z2ABK9J", (const uint8_t *)"", 0));
}

static void test_fp(void)
{
    uint8_t sha[32];
    for (int i = 0; i < 32; i++) {
        sha[i] = (uint8_t)(i * 17 + 0x0A);
    }
    char t[IRK_FP_TEXT];
    irk_fp_text(sha, t);
    CHECK_EQ(strlen(t), 95);
    CHECK(strncmp(t, "0A:1B:2C:3D:", 12) == 0);
    CHECK(strcmp(t + 93, "19") == 0);
    char l[4][IRK_FP_LINE];
    irk_fp_lines(sha, l);
    CHECK(strcmp(l[0], "0A1B 2C3D 4E5F 7081") == 0);
    CHECK(strcmp(l[3], "A2B3 C4D5 E6F7 0819") == 0);
    // The lines hold the same digits as the text.
    char a[65] = "", b[65] = "";
    for (int i = 0, j = 0; t[i]; i++) {
        if (t[i] != ':') {
            a[j++] = t[i];
        }
    }
    for (int r = 0, j = 0; r < 4; r++) {
        for (int i = 0; l[r][i]; i++) {
            if (l[r][i] != ' ') {
                b[j++] = l[r][i];
            }
        }
        CHECK_EQ(strlen(l[r]), 19);
    }
    CHECK(strcmp(a, b) == 0);
}

static const char *KEY = "K7QW3RMX";

static irk_gate_result gate_bytes(irk_gate *g, const uint8_t *d, size_t n, size_t *used)
{
    irk_gate_init(g);
    return irk_gate_feed(g, KEY, d, n, used);
}

static void test_gate(void)
{
    irk_gate g;
    size_t used;
    uint8_t out[64];
    // KEY and HELLO in one piece: the gate takes the KEY only.
    static const uint8_t both[] = {0xB7, 0x05, 0x09, 0x00, 0x08, 'K', '7', 'Q', 'W', '3', 'R', 'M', 'X',
                                   0xB7, 0x01, 0x02, 0x00, 0x01, 0x00};
    CHECK_EQ(gate_bytes(&g, both, sizeof(both), &used), IRK_GATE_OK);
    CHECK_EQ(used, 13);
    CHECK_EQ(irk_gate_reply(&g, out, sizeof(out)), 4);
    CHECK(out[0] == 0xB7 && out[1] == IRH_KEY_OK && out[2] == 0 && out[3] == 0);
    // A byte at a time; nothing more taken once it's decided.
    irk_gate_init(&g);
    for (size_t i = 0; i < 12; i++) {
        CHECK_EQ(irk_gate_feed(&g, KEY, both + i, 1, &used), IRK_GATE_MORE);
        CHECK_EQ(used, 1);
    }
    CHECK_EQ(irk_gate_feed(&g, KEY, both + 12, 7, &used), IRK_GATE_OK);
    CHECK_EQ(used, 1);
    CHECK_EQ(irk_gate_feed(&g, KEY, both + 13, 6, &used), IRK_GATE_OK);
    CHECK_EQ(used, 0);
    // Lower case is the same key.
    static const uint8_t lower[] = {0xB7, 0x05, 0x09, 0x00, 0x08, 'k', '7', 'q', 'w', '3', 'r', 'm', 'x'};
    CHECK_EQ(gate_bytes(&g, lower, sizeof(lower), &used), IRK_GATE_OK);
    // Wrong key.
    static const uint8_t wrong[] = {0xB7, 0x05, 0x09, 0x00, 0x08, 'K', '7', 'Q', 'W', '3', 'R', 'M', 'A'};
    CHECK_EQ(gate_bytes(&g, wrong, sizeof(wrong), &used), IRK_GATE_WRONG);
    CHECK(irk_gate_reply(&g, out, sizeof(out)) > 6 && out[1] == IRH_ERR && out[4] == IRH_ERR_BAD &&
          out[5] == IRH_KEY);
    // The key's prefix, or the key and more, is wrong too.
    static const uint8_t shorter[] = {0xB7, 0x05, 0x08, 0x00, 0x07, 'K', '7', 'Q', 'W', '3', 'R', 'M'};
    CHECK_EQ(gate_bytes(&g, shorter, sizeof(shorter), &used), IRK_GATE_WRONG);
    static const uint8_t empty[] = {0xB7, 0x05, 0x01, 0x00, 0x00};
    CHECK_EQ(gate_bytes(&g, empty, sizeof(empty), &used), IRK_GATE_WRONG);
    // Decided at the first wrong byte.
    static const uint8_t at[] = {'A', 'T', '\r'};
    CHECK_EQ(gate_bytes(&g, at, sizeof(at), &used), IRK_GATE_NOT_KEY);
    CHECK_EQ(used, 1);
    CHECK_EQ(g.about, 0);
    static const uint8_t hello[] = {0xB7, 0x01, 0x02, 0x00, 0x01, 0x00};
    CHECK_EQ(gate_bytes(&g, hello, sizeof(hello), &used), IRK_GATE_NOT_KEY);
    CHECK_EQ(used, 2);
    CHECK_EQ(g.about, IRH_HELLO);
    // A text length that doesn't match the payload, or a payload too long.
    static const uint8_t badlen[] = {0xB7, 0x05, 0x03, 0x00, 0x05, 'A', 'B'};
    CHECK_EQ(gate_bytes(&g, badlen, sizeof(badlen), &used), IRK_GATE_NOT_KEY);
    CHECK_EQ(g.about, IRH_KEY);
    CHECK(irk_gate_reply(&g, out, sizeof(out)) > 0 && memcmp(out + 7, "bad KEY", 7) == 0);
    static const uint8_t toolong[] = {0xB7, 0x05, 0x01, 0x01};
    CHECK_EQ(gate_bytes(&g, toolong, sizeof(toolong), &used), IRK_GATE_NOT_KEY);
    static const uint8_t zero[] = {0xB7, 0x05, 0x00, 0x00};
    CHECK_EQ(gate_bytes(&g, zero, sizeof(zero), &used), IRK_GATE_NOT_KEY);
    // Undecided: no reply.
    irk_gate_init(&g);
    CHECK_EQ(irk_gate_reply(&g, out, sizeof(out)), 0);
    size_t n = irk_gate_timeout_reply(out, sizeof(out));
    CHECK(n == 16 && out[1] == IRH_ERR && out[5] == 0);
}

static void test_limit(void)
{
    irk_limiter l;
    irk_limit_init(&l);
    uint32_t a = 0x0A00000Au, b = 0x0B00000Bu;
    uint64_t t = 1000 * SEC;
    for (int i = 0; i < 4; i++) {
        CHECK(irk_limit_allowed(&l, a, t));
        CHECK(!irk_limit_fail(&l, a, t + i * SEC));
    }
    CHECK(irk_limit_allowed(&l, a, t + 4 * SEC));
    CHECK(irk_limit_fail(&l, a, t + 4 * SEC));
    CHECK(!irk_limit_allowed(&l, a, t + 4 * SEC));
    CHECK(!irk_limit_allowed(&l, a, t + 63 * SEC));
    // Others still may.
    CHECK(irk_limit_allowed(&l, b, t + 5 * SEC));
    // A minute later it may try again, five more times.
    CHECK(irk_limit_allowed(&l, a, t + 64 * SEC));
    for (int i = 0; i < 4; i++) {
        CHECK(!irk_limit_fail(&l, a, t + 64 * SEC));
    }
    CHECK(irk_limit_fail(&l, a, t + 64 * SEC));
    CHECK(!irk_limit_allowed(&l, a, t + 65 * SEC));
    // Tries over more than a minute don't add up.
    irk_limit_init(&l);
    for (int i = 0; i < 10; i++) {
        CHECK(!irk_limit_fail(&l, b, t + (uint64_t)i * 20 * SEC));
        CHECK(irk_limit_allowed(&l, b, t + (uint64_t)i * 20 * SEC));
    }
    // A right key clears the count.
    irk_limit_init(&l);
    for (int i = 0; i < 4; i++) {
        irk_limit_fail(&l, a, t);
    }
    irk_limit_ok(&l, a);
    CHECK(!irk_limit_fail(&l, a, t));
    CHECK(irk_limit_allowed(&l, a, t));
    // Every slot locked: a new address waits too, until they unlock.
    irk_limit_init(&l);
    for (uint32_t s = 1; s <= IRK_LIMIT_SLOTS; s++) {
        for (int i = 0; i < IRK_LIMIT_TRIES; i++) {
            irk_limit_fail(&l, s, t);
        }
        CHECK(!irk_limit_allowed(&l, s, t));
    }
    CHECK(!irk_limit_allowed(&l, 999, t + SEC));
    CHECK(!irk_limit_fail(&l, 999, t + SEC));
    CHECK(irk_limit_allowed(&l, 999, t + 61 * SEC));
    // With one slot free of a lock, a new address takes it.
    irk_limit_init(&l);
    for (uint32_t s = 1; s <= IRK_LIMIT_SLOTS; s++) {
        irk_limit_fail(&l, s, t + s);
    }
    CHECK(irk_limit_allowed(&l, 999, t + 100));
    irk_limit_fail(&l, 999, t + 100);
    // Address 1 had the oldest tries, so it was the one replaced.
    CHECK_EQ(l.e[0].addr, 999);
}

// --- tcp-key.hex: the gate, then a TCP session, per connection ---

typedef struct {
    uint8_t out[4096];
    size_t n;
} host;

static void h_write(void *ctx, const uint8_t *data, size_t n)
{
    host *h = ctx;
    if (h->n + n <= sizeof(h->out)) {
        memcpy(h->out + h->n, data, n);
    }
    h->n += n;
}

static bool h_busy(void *ctx)
{
    (void)ctx;
    return false;
}

static size_t hex_line(const char *p, uint8_t *out, size_t cap)
{
    size_t n = 0;
    while (*p) {
        char *end;
        unsigned long v = strtoul(p, &end, 16);
        if (end == p) {
            p++;
            continue;
        }
        if (n < cap) {
            out[n++] = (uint8_t)v;
        }
        p = end;
    }
    return n;
}

static void replay(const char *name)
{
    static const irh_caps caps = {IRH_BAUDS_SIR, RAW_TX_QUEUE, RAW_ECHO_GUARD_US,
                                  IRH_MODES_RAW | IRH_MODES_SYNC, "fa94d38"};
    static uint8_t buf[IRH_MAX_PAYLOAD];
    char path[128];
    snprintf(path, sizeof(path), "fixtures/irhost/%s", name);
    FILE *f = fopen(path, "r");
    CHECK(f != NULL);
    if (!f) {
        return;
    }
    irh_owner o = {0};
    static host h;
    memset(&h, 0, sizeof(h));
    irh_session s;
    irh_io io = {h_write, h_busy, &h};
    irh_session_init(&s, IRH_HOLDER_TCP, &o, &caps, &io, buf);
    irk_gate g;
    char key[IRK_KEY_LEN + 1] = "";
    static uint8_t want[4096];
    size_t wn = 0;
    bool open = false, closed = false;
    int conns = 0, oks = 0, refusals = 0;
    char line[512];
    while (fgets(line, sizeof(line), f)) {
        uint8_t b[256];
        if (strncmp(line, "= key ", 6) == 0) {
            snprintf(key, sizeof(key), "%.8s", line + 6);
            CHECK(irk_key_valid(key));
        } else if (strncmp(line, "= connect", 9) == 0) {
            if (open) {
                irh_close(&s);
            }
            irk_gate_init(&g);
            open = true;
            closed = false;
            conns++;
        } else if (line[0] == '>') {
            CHECK(open && !closed);
            CHECK(h.n == wn && memcmp(h.out, want, wn) == 0);
            size_t n = hex_line(line + 1, b, sizeof(b));
            size_t used = 0;
            if (g.result == IRK_GATE_MORE) {
                irk_gate_result r = irk_gate_feed(&g, key, b, n, &used);
                if (r != IRK_GATE_MORE) {
                    uint8_t rep[64];
                    h_write(&h, rep, irk_gate_reply(&g, rep, sizeof(rep)));
                    if (r == IRK_GATE_OK) {
                        oks++;
                        irh_open(&s, 0);
                    } else {
                        refusals++;
                        closed = true;
                    }
                }
            }
            if (g.result == IRK_GATE_OK && used < n) {
                irh_feed(&s, b + used, n - used, 0);
            }
        } else if (line[0] == '<') {
            size_t n = hex_line(line + 1, b, sizeof(b));
            memcpy(want + wn, b, n);
            wn += n;
        }
    }
    fclose(f);
    CHECK_EQ(conns, 3);
    CHECK_EQ(oks, 1);
    CHECK_EQ(refusals, 2);
    CHECK_EQ(h.n, wn);
    CHECK(h.n == wn && memcmp(h.out, want, wn) == 0);
    if (h.n != wn || memcmp(h.out, want, wn) != 0) {
        fprintf(stderr, "%s: got", name);
        for (size_t i = 0; i < h.n; i++) {
            fprintf(stderr, " %02X", h.out[i]);
        }
        fprintf(stderr, "\n");
    }
}

void test_irkey(void)
{
    test_key();
    test_fp();
    test_gate();
    test_limit();
    replay("tcp-key.hex");
}
