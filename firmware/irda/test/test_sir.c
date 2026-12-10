// SPDX-License-Identifier: GPL-3.0-or-later
// SIR framing: FCS, escapes, round trip and rejection of bad frames.
#include <string.h>
#include "check.h"
#include "sir.h"

static size_t feed(sir_decoder *d, const uint8_t *p, size_t n, uint8_t *got, size_t *got_len)
{
    size_t frames = 0;
    for (size_t i = 0; i < n; i++) {
        size_t fl = sir_decode_byte(d, p[i]);
        if (fl) {
            memcpy(got, d->buf, fl);
            *got_len = fl;
            frames++;
        }
    }
    return frames;
}

static void test_fcs(void)
{
    // CRC-16/X-25 check value: the FCS as sent is the complement.
    const uint8_t s[] = "123456789";
    CHECK_EQ((uint16_t)~sir_fcs(s, 9), 0x906e);
    // A frame followed by its FCS leaves the fixed residue.
    uint8_t f[11];
    memcpy(f, s, 9);
    uint16_t fcs = (uint16_t)~sir_fcs(s, 9);
    f[9] = (uint8_t)fcs;
    f[10] = (uint8_t)(fcs >> 8);
    CHECK_EQ(sir_fcs(f, 11), SIR_FCS_GOOD);
}

static void test_round_trip(void)
{
    uint8_t frame[300];
    for (int i = 0; i < 300; i++) {
        frame[i] = (uint8_t)i;
    }
    uint8_t enc[SIR_ENCODED_MAX(300, 10)];
    size_t n = sir_encode(enc, sizeof(enc), 10, frame, 2, frame + 2, 298);
    CHECK(n > 0);
    for (int i = 0; i < 10; i++) {
        CHECK_EQ(enc[i], SIR_XBOF);
    }
    CHECK_EQ(enc[10], SIR_BOF);
    CHECK_EQ(enc[n - 1], SIR_EOF);
    // Nothing between BOF and EOF may be a raw BOF or EOF, and every CE is
    // followed by an escaped C0, C1 or 7D.
    int escapes = 0;
    for (size_t i = 11; i < n - 1; i++) {
        CHECK(enc[i] != SIR_BOF && enc[i] != SIR_EOF);
        if (enc[i] == SIR_CE) {
            uint8_t e = enc[++i] ^ SIR_ESC_XOR;
            CHECK(e == SIR_BOF || e == SIR_EOF || e == SIR_CE);
            escapes++;
        }
    }
    // 0..299 holds 0x7d, 0xc0 and 0xc1 once each; the FCS may add more.
    CHECK(escapes >= 3);

    sir_decoder d;
    sir_decoder_init(&d);
    uint8_t got[SIR_MAX_FRAME];
    size_t got_len = 0;
    CHECK_EQ(feed(&d, enc, n, got, &got_len), 1);
    CHECK_EQ(got_len, 300);
    CHECK(memcmp(got, frame, 300) == 0);
    CHECK_EQ(d.good, 1);
    CHECK_EQ(d.bad_fcs, 0);

    // Escaped bytes in the FCS itself: find a payload whose FCS has one.
    int found = 0;
    for (int v = 0; v < 65536 && !found; v++) {
        uint8_t p[2] = {(uint8_t)v, (uint8_t)(v >> 8)};
        uint16_t f = (uint16_t)~sir_fcs(p, 2);
        uint8_t lo = (uint8_t)f, hi = (uint8_t)(f >> 8);
        if (lo == SIR_BOF || lo == SIR_EOF || lo == SIR_CE || hi == SIR_BOF || hi == SIR_EOF || hi == SIR_CE) {
            uint8_t e[16];
            size_t m = sir_encode(e, sizeof(e), 0, p, 2, NULL, 0);
            sir_decoder_init(&d);
            CHECK_EQ(feed(&d, e, m, got, &got_len), 1);
            CHECK_EQ(got_len, 2);
            CHECK(memcmp(got, p, 2) == 0);
            found = 1;
        }
    }
    CHECK(found);

    // Too small an output buffer is refused.
    CHECK_EQ(sir_encode(enc, 8, 0, frame, 10, NULL, 0), 0);
}

static void test_bad_frames(void)
{
    uint8_t frame[] = {0xff, 0x93, 0x01, 0x02, 0x03};
    uint8_t enc[64];
    size_t n = sir_encode(enc, sizeof(enc), 0, frame, sizeof(frame), NULL, 0);
    sir_decoder d;
    uint8_t got[SIR_MAX_FRAME];
    size_t got_len;

    // One flipped bit in the middle.
    uint8_t bad[64];
    memcpy(bad, enc, n);
    bad[3] ^= 0x01;
    sir_decoder_init(&d);
    CHECK_EQ(feed(&d, bad, n, got, &got_len), 0);
    CHECK_EQ(d.bad_fcs, 1);

    // Frame too short to carry an FCS.
    const uint8_t shortf[] = {SIR_BOF, 0x12, 0x34, SIR_EOF};
    sir_decoder_init(&d);
    CHECK_EQ(feed(&d, shortf, sizeof(shortf), got, &got_len), 0);
    CHECK_EQ(d.bad_fcs, 1);

    // CE then EOF aborts; the next good frame still comes through.
    const uint8_t abort_seq[] = {SIR_BOF, 0x11, SIR_CE, SIR_EOF};
    sir_decoder_init(&d);
    CHECK_EQ(feed(&d, abort_seq, sizeof(abort_seq), got, &got_len), 0);
    CHECK_EQ(feed(&d, enc, n, got, &got_len), 1);
    CHECK_EQ(d.aborted, 1);
    CHECK_EQ(got_len, sizeof(frame));

    // Noise before the BOF and extra BOFs are ignored.
    uint8_t noisy[80] = {0x12, 0x55, SIR_EOF, SIR_BOF, SIR_BOF};
    memcpy(noisy + 5, enc, n);
    sir_decoder_init(&d);
    CHECK_EQ(feed(&d, noisy, n + 5, got, &got_len), 1);
    CHECK_EQ(d.bad_fcs, 0);

    // A frame longer than the buffer is dropped.
    static uint8_t big[SIR_MAX_FRAME + 10];
    memset(big, 0x55, sizeof(big));
    big[0] = SIR_BOF;
    big[sizeof(big) - 1] = SIR_EOF;
    sir_decoder_init(&d);
    CHECK_EQ(feed(&d, big, sizeof(big), got, &got_len), 0);
    CHECK_EQ(d.overrun, 1);
}

void test_sir(void)
{
    test_fcs();
    test_round_trip();
    test_bad_frames();
}
