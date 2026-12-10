// SPDX-License-Identifier: GPL-3.0-or-later
// Frames captured from a Palm T|X's discovery: parse them, and check that a
// secondary answers in the right slot with a valid XID response.
#include <stdlib.h>
#include <string.h>
#include "check.h"
#include "irlap.h"

#define MAX_FIXTURE 16

typedef struct fixture_frame {
    uint8_t b[64];
    size_t n;   // FCS included
} fixture_frame;

static int load_fixture(const char *path, fixture_frame *out, int max)
{
    FILE *f = fopen(path, "r");
    if (!f) {
        fprintf(stderr, "can't open %s\n", path);
        return 0;
    }
    char line[512];
    int count = 0;
    while (count < max && fgets(line, sizeof(line), f)) {
        if (line[0] == '#' || line[0] == '\n') {
            continue;
        }
        fixture_frame *fr = &out[count];
        fr->n = 0;
        char *p = line;
        for (;;) {
            char *end;
            unsigned long v = strtoul(p, &end, 16);
            if (end == p || fr->n >= sizeof(fr->b)) {
                break;
            }
            fr->b[fr->n++] = (uint8_t)v;
            p = end;
        }
        if (fr->n) {
            count++;
        }
    }
    fclose(f);
    return count;
}

// One link with a fake clock; everything it sends is kept for decoding.
typedef struct fake {
    uint32_t t;
    uint32_t baud;
    uint32_t rand_value;
    uint8_t sent[4096];
    size_t sent_len;
    int sends;
    int indications;
    irlap_device found;
} fake;

static void f_send(void *u, const uint8_t *b, size_t n)
{
    fake *f = u;
    if (f->sent_len + n <= sizeof(f->sent)) {
        memcpy(f->sent + f->sent_len, b, n);
        f->sent_len += n;
    }
    f->sends++;
}
static uint32_t f_now(void *u) { return ((fake *)u)->t; }
static void f_baud(void *u, uint32_t b) { ((fake *)u)->baud = b; }
static uint32_t f_rand(void *u) { return ((fake *)u)->rand_value; }
static void f_found(void *u, const irlap_device *d)
{
    fake *f = u;
    f->found = *d;
    f->indications++;
}

static const irlap_config pollen_cfg = {
    .addr = 0x11223344,
    .hints = {0x84, 0x24},
    .hint_len = 2,
    .nickname = "Pollen",
    .baud_mask = IRLAP_BAUD_SIR_ALL,
};

// Feeds a captured frame (FCS included) as SIR bytes.
static void feed_frame(irlap *l, const fixture_frame *fr)
{
    uint8_t enc[SIR_ENCODED_MAX(64, 10)];
    size_t n = sir_encode(enc, sizeof(enc), 10, fr->b, fr->n - 2, NULL, 0);
    irlap_rx(l, enc, n);
}

// Decodes the frames f->sent holds.
static int decode_sent(fake *f, uint8_t frames[][64], size_t *lens, int max)
{
    sir_decoder d;
    sir_decoder_init(&d);
    int count = 0;
    for (size_t i = 0; i < f->sent_len; i++) {
        size_t fl = sir_decode_byte(&d, f->sent[i]);
        if (fl && count < max && fl <= 64) {
            memcpy(frames[count], d.buf, fl);
            lens[count++] = fl;
        }
    }
    CHECK_EQ(d.bad_fcs, 0);
    return count;
}

static void test_parse(const fixture_frame *fx, int n)
{
    CHECK_EQ(n, 7);
    for (int i = 0; i < n; i++) {
        CHECK_EQ(sir_fcs(fx[i].b, fx[i].n), SIR_FCS_GOOD);
        // Our encoder gives the same FCS bytes the Palm sent.
        uint8_t enc[SIR_ENCODED_MAX(64, 0)];
        size_t m = sir_encode(enc, sizeof(enc), 0, fx[i].b, fx[i].n - 2, NULL, 0);
        sir_decoder d;
        sir_decoder_init(&d);
        size_t got = 0;
        for (size_t k = 0; k < m; k++) {
            size_t fl = sir_decode_byte(&d, enc[k]);
            if (fl) {
                got = fl;
            }
        }
        CHECK_EQ(got, fx[i].n - 2);
        CHECK(memcmp(d.buf, fx[i].b, fx[i].n) == 0);

        irlap_xid x;
        CHECK(irlap_parse_xid(fx[i].b, fx[i].n - 2, &x));
        CHECK(x.command);
        CHECK_EQ(x.src, 0x2f28205a);
        CHECK_EQ(x.dst, 0xffffffff);
        CHECK_EQ(x.flags, 0x01);   // 6 slots, keep addresses
        CHECK_EQ(x.version, 0);
        if (i < 6) {
            CHECK_EQ(x.slot, i);
            CHECK(!x.has_info);
        } else {
            CHECK_EQ(x.slot, 0xff);
            CHECK(x.has_info);
            CHECK_EQ(x.info.hint_len, 2);
            CHECK_EQ(x.info.hints[0], 0x82);   // PDA, more hints follow
            CHECK_EQ(x.info.hints[1], 0x20);   // IrOBEX
            CHECK_EQ(x.info.charset, 0);
            CHECK(strcmp(x.info.nickname, "TX") == 0);
        }
    }
}

// The secondary with a fixed random number picks slot 3 and replies once.
static void test_reply_slot(const fixture_frame *fx)
{
    static fake f;
    static irlap l;
    memset(&f, 0, sizeof(f));
    f.t = 1000;
    f.rand_value = 3;
    const irlap_ops ops = {.send = f_send, .now_ms = f_now, .set_baud = f_baud, .random = f_rand,
                           .discovery_indication = f_found};
    irlap_init(&l, &pollen_cfg, &ops, &f);
    CHECK_EQ(f.baud, 9600);

    for (int i = 0; i < 6; i++) {
        int before = f.sends;
        feed_frame(&l, &fx[i]);
        CHECK_EQ(f.sends - before, i == 3 ? 1 : 0);
        f.t += 90;
        irlap_poll(&l);
    }
    feed_frame(&l, &fx[6]);
    CHECK_EQ(f.sends, 1);
    CHECK_EQ(f.indications, 1);
    CHECK_EQ(f.found.addr, 0x2f28205a);
    CHECK(strcmp(f.found.nickname, "TX") == 0);

    uint8_t frames[4][64];
    size_t lens[4];
    CHECK_EQ(decode_sent(&f, frames, lens, 4), 1);
    const uint8_t *r = frames[0];
    // Leading XBOFs so the Palm's receiver has settled.
    CHECK_EQ(f.sent[0], SIR_XBOF);
    CHECK_EQ(r[0], 0xfe);   // broadcast address, response
    CHECK_EQ(r[1], 0xbf);   // XID response, F set
    irlap_xid x;
    CHECK(irlap_parse_xid(r, lens[0], &x));
    CHECK(!x.command);
    CHECK_EQ(x.src, 0x11223344);
    CHECK_EQ(x.dst, 0x2f28205a);
    CHECK_EQ(x.flags, 0x01);
    CHECK_EQ(x.slot, 3);
    CHECK_EQ(x.version, 0);
    CHECK(x.has_info);
    CHECK_EQ(x.info.hint_len, 2);
    CHECK_EQ(x.info.hints[0], 0x84);
    CHECK_EQ(x.info.hints[1], 0x24);
    CHECK(strcmp(x.info.nickname, "Pollen") == 0);
    CHECK_EQ(lens[0], 14 + 2 + 1 + 6);
}

// With the built-in random numbers, every round gets exactly one reply in a
// slot from 0 to 5, and the slots vary.
static void test_random_slots(const fixture_frame *fx)
{
    static fake f;
    static irlap l;
    memset(&f, 0, sizeof(f));
    f.t = 5000;
    const irlap_ops ops = {.send = f_send, .now_ms = f_now, .set_baud = f_baud};
    irlap_init(&l, &pollen_cfg, &ops, &f);
    unsigned seen = 0;
    for (int round = 0; round < 40; round++) {
        int replies = 0;
        for (int i = 0; i < 7; i++) {
            f.sent_len = 0;
            int before = f.sends;
            feed_frame(&l, &fx[i]);
            if (f.sends != before) {
                replies++;
                uint8_t frames[2][64];
                size_t lens[2];
                CHECK_EQ(decode_sent(&f, frames, lens, 2), 1);
                CHECK_EQ(frames[0][12], i);
                CHECK(i < 6);
                seen |= 1u << i;
            }
            f.t += 90;
            irlap_poll(&l);
        }
        CHECK_EQ(replies, 1);
        f.t += 500;
        irlap_poll(&l);
    }
    CHECK(__builtin_popcount(seen) >= 3);
}

void test_capture(void)
{
    static fixture_frame fx[MAX_FIXTURE];
    int n = load_fixture("fixtures/tx-discovery-9600.txt", fx, MAX_FIXTURE);
    test_parse(fx, n);
    if (n == 7) {
        test_reply_slot(fx);
        test_random_slots(fx);
    }
}
