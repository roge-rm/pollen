// SPDX-License-Identifier: GPL-3.0-or-later
// The Telnet filter, both ways.
#include <string.h>
#include "check.h"
#include "telnet.h"

static uint8_t out[256], reply[256];
static size_t out_len, reply_len;

static void from(telnet *t, const char *in, size_t n)
{
    out_len = telnet_from_server(t, (const uint8_t *)in, n, out, reply, &reply_len);
}

#define SAME(buf, len, want) do { \
    CHECK_EQ((len), sizeof(want) - 1); \
    CHECK(memcmp((buf), (want), sizeof(want) - 1) == 0); \
} while (0)

static void test_from_server(void)
{
    telnet t;
    telnet_init(&t, false);

    from(&t, "hi", 2);
    SAME(out, out_len, "hi");
    CHECK_EQ(reply_len, 0);

    // DO anything: WONT. WILL ECHO and SGA: DO. Any other WILL: DONT.
    static const char neg[] = "a\xff\xfd\x18" "b\xff\xfb\x01\xff\xfb\x03\xff\xfb\x1f" "c";
    from(&t, neg, sizeof(neg) - 1);
    SAME(out, out_len, "abc");
    SAME(reply, reply_len, "\xff\xfc\x18\xff\xfd\x01\xff\xfd\x03\xff\xfe\x1f");

    // Asked again: agreed ones aren't answered, refused ones are.
    static const char again[] = "\xff\xfb\x01\xff\xfd\x01";
    from(&t, again, sizeof(again) - 1);
    CHECK_EQ(out_len, 0);
    SAME(reply, reply_len, "\xff\xfc\x01");

    // WONT ECHO after it was agreed: DONT, once.
    static const char wont[] = "\xff\xfc\x01\xff\xfc\x01\xff\xfe\x05";
    from(&t, wont, sizeof(wont) - 1);
    SAME(reply, reply_len, "\xff\xfe\x01");

    // IAC IAC is 0xff; other commands and subnegotiation are dropped.
    static const char mix[] = "x\xff\xffy\xff\xf1z\xff\xfa\x18\x01\xff\xff\x02\xff\xf0w";
    from(&t, mix, sizeof(mix) - 1);
    SAME(out, out_len, "x\xffyzw");

    // CR NUL is CR; CR LF stays.
    static const char cr[] = "a\r\0b\r\nc";
    from(&t, cr, sizeof(cr) - 1);
    SAME(out, out_len, "a\rb\r\nc");

    // Split across chunks.
    from(&t, "1\xff", 2);
    SAME(out, out_len, "1");
    from(&t, "\xfd", 1);
    CHECK_EQ(out_len, 0);
    CHECK_EQ(reply_len, 0);
    from(&t, "\x22" "2", 2);
    SAME(out, out_len, "2");
    SAME(reply, reply_len, "\xff\xfc\x22");
    from(&t, "\r", 1);
    from(&t, "\0" "3", 2);
    SAME(out, out_len, "3");
    from(&t, "\xff\xfa\x01", 3);
    from(&t, "\x02\xff", 2);
    from(&t, "\xf0" "4", 2);
    SAME(out, out_len, "4");

    // Raw: untouched.
    telnet_init(&t, true);
    from(&t, neg, sizeof(neg) - 1);
    CHECK_EQ(out_len, sizeof(neg) - 1);
    CHECK(memcmp(out, neg, out_len) == 0);
    CHECK_EQ(reply_len, 0);
}

static void test_to_server(void)
{
    telnet t;
    telnet_init(&t, false);
    size_t taken;
    static const char in[] = "a\xff" "b\rc\r\nd\r";
    size_t n = telnet_to_server(&t, (const uint8_t *)in, sizeof(in) - 1, out, sizeof(out), &taken);
    // The last CR is held.
    SAME(out, n, "a\xff\xff" "b\r\0c\r\nd");
    CHECK_EQ(taken, sizeof(in) - 1);
    CHECK(t.cr_held);
    // Nothing more from the PDA: CR NUL.
    n = telnet_flush_to_server(&t, out, sizeof(out));
    SAME(out, n, "\r\0");
    CHECK_EQ(telnet_flush_to_server(&t, out, sizeof(out)), 0);

    // CR LF split across chunks stays CR LF.
    n = telnet_to_server(&t, (const uint8_t *)"x\r", 2, out, sizeof(out), &taken);
    SAME(out, n, "x");
    CHECK_EQ(taken, 2);
    n = telnet_to_server(&t, (const uint8_t *)"\ny", 2, out, sizeof(out), &taken);
    SAME(out, n, "\r\ny");
    CHECK_EQ(taken, 2);
    CHECK(!t.cr_held);
    // CR then something else: CR NUL first.
    telnet_to_server(&t, (const uint8_t *)"\r", 1, out, sizeof(out), &taken);
    n = telnet_to_server(&t, (const uint8_t *)"z", 1, out, sizeof(out), &taken);
    SAME(out, n, "\r\0z");
    // A held CR that doesn't fit yet: nothing taken.
    telnet_to_server(&t, (const uint8_t *)"\r", 1, out, sizeof(out), &taken);
    n = telnet_to_server(&t, (const uint8_t *)"z", 1, out, 1, &taken);
    CHECK_EQ(n, 0);
    CHECK_EQ(taken, 0);
    CHECK(t.cr_held);
    telnet_init(&t, false);

    // Stops before a pair that won't fit.
    n = telnet_to_server(&t, (const uint8_t *)"ab\xff", 3, out, 3, &taken);
    SAME(out, n, "ab");
    CHECK_EQ(taken, 2);

    telnet_init(&t, true);
    n = telnet_to_server(&t, (const uint8_t *)in, sizeof(in) - 1, out, sizeof(out), &taken);
    CHECK_EQ(n, sizeof(in) - 1);
    CHECK(memcmp(out, in, n) == 0);
    CHECK(!t.cr_held);
}

void test_telnet(void)
{
    test_from_server();
    test_to_server();
}
