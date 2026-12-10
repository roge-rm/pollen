// SPDX-License-Identifier: GPL-3.0-or-later
// OBEX client against our own OBEX server, joined by two byte pipes that
// pass bytes in odd slices. Checks the packets, the object as received and
// the results.
#include <stdbool.h>
#include <string.h>
#include "check.h"
#include "obex.h"
#include "obex_client.h"

#define PIPE_MAX 8192

typedef struct pipe {
    uint8_t b[PIPE_MAX];
    size_t n;
} pipe_t;

static struct {
    obex srv;
    obex_client cli;
    pipe_t c2s, s2c;

    // Client side.
    uint8_t file[40000];
    uint32_t file_len;
    long fail_at;            // read fails at this offset, -1 never
    int no_room;             // send refuses this many times
    int done, progress_calls;
    obex_client_result result;
    uint8_t code;
    uint32_t last_progress;
    int cli_packets;
    size_t cli_max_packet;
    uint8_t cli_ops[64];     // opcode of each packet sent

    // Server side.
    int begins, ends, oks;
    int refuse;
    char name[OBEX_MAX_NAME];
    char type[OBEX_MAX_TYPE];
    int64_t length;
    uint8_t got[40000];
    size_t got_len;
    uint16_t fake_max;       // rewrites the Connect reply's max packet if set
    uint8_t fake_code;       // replaces the Connect reply if set
} t;

// --- Client ops ---

static bool c_send(void *u, const uint8_t *d, size_t n)
{
    (void)u;
    if (t.no_room) {
        t.no_room--;
        return false;
    }
    CHECK(t.c2s.n + n <= PIPE_MAX);
    if (t.c2s.n + n > PIPE_MAX) {
        return false;
    }
    memcpy(t.c2s.b + t.c2s.n, d, n);
    t.c2s.n += n;
    if (t.cli_packets < 64) {
        t.cli_ops[t.cli_packets] = d[0];
    }
    t.cli_packets++;
    if (n > t.cli_max_packet) {
        t.cli_max_packet = n;
    }
    CHECK_EQ((size_t)(d[1] << 8 | d[2]), n);
    return true;
}

static long c_read(void *u, uint32_t off, uint8_t *buf, size_t n)
{
    (void)u;
    if (t.fail_at >= 0 && off + n > (uint32_t)t.fail_at) {
        return OBEX_READ_ERROR;
    }
    if (off >= t.file_len) {
        return 0;
    }
    if (off + n > t.file_len) {
        n = t.file_len - off;
    }
    memcpy(buf, t.file + off, n);
    return (long)n;
}

static void c_progress(void *u, uint32_t done, uint32_t total)
{
    (void)u;
    CHECK(done >= t.last_progress);
    CHECK(done <= total);
    t.last_progress = done;
    t.progress_calls++;
}

static void c_done(void *u, obex_client_result r, uint8_t code)
{
    (void)u;
    t.done++;
    t.result = r;
    t.code = code;
}

static const obex_client_ops cops = {
    .send = c_send, .read = c_read, .progress = c_progress, .done = c_done,
};

// --- Server ops ---

static bool s_send(void *u, const uint8_t *d, size_t n)
{
    (void)u;
    uint8_t p[16];
    if (d[0] == OBEX_RSP_SUCCESS && n == 7 && (t.fake_max || t.fake_code)) {
        memcpy(p, d, n);
        if (t.fake_max) {
            p[5] = (uint8_t)(t.fake_max >> 8);
            p[6] = (uint8_t)t.fake_max;
        }
        if (t.fake_code) {
            p[0] = t.fake_code;
            p[1] = 0;
            p[2] = 3;
            n = 3;
        }
        t.fake_max = 0;
        t.fake_code = 0;
        d = p;
    }
    CHECK(t.s2c.n + n <= PIPE_MAX);
    memcpy(t.s2c.b + t.s2c.n, d, n);
    t.s2c.n += n;
    return true;
}

static int s_begin(void *u, const char *name, const char *type, int64_t length)
{
    (void)u;
    t.begins++;
    strcpy(t.name, name);
    strcpy(t.type, type);
    t.length = length;
    t.got_len = 0;
    return t.refuse;
}

static void s_data(void *u, const uint8_t *d, size_t n)
{
    (void)u;
    if (t.got_len + n <= sizeof(t.got)) {
        memcpy(t.got + t.got_len, d, n);
        t.got_len += n;
    }
}

static void s_end(void *u, bool ok)
{
    (void)u;
    t.ends++;
    t.oks += ok;
}

static const obex_ops sops = {
    .send = s_send, .put_begin = s_begin, .put_data = s_data, .put_end = s_end,
};

// --- Pipes ---

static void setup(uint32_t len)
{
    memset(&t, 0, sizeof(t));
    t.fail_at = -1;
    t.result = (obex_client_result)99;   // so a missing done shows
    t.file_len = len;
    for (uint32_t i = 0; i < len; i++) {
        t.file[i] = (uint8_t)(i * 13 + (i >> 8));
    }
    obex_init(&t.srv, &sops, NULL);
    obex_client_init(&t.cli, &cops, NULL);
}

// Moves bytes both ways in slices of 1, 7, 61 and 500 until both pipes are
// empty, or for steps rounds if steps is set.
static void run_steps(int steps)
{
    static const size_t cuts[] = {1, 7, 61, 500};
    int k = 0;
    for (int round = 0; round < 100000 && (steps <= 0 || round < steps); round++) {
        if (!t.c2s.n && !t.s2c.n) {
            obex_client_pump(&t.cli);
            if (!t.c2s.n) {
                break;
            }
        }
        size_t cut = cuts[k++ % 4];
        if (t.c2s.n) {
            size_t m = t.c2s.n < cut ? t.c2s.n : cut;
            uint8_t tmp[500];
            memcpy(tmp, t.c2s.b, m);
            memmove(t.c2s.b, t.c2s.b + m, t.c2s.n - m);
            t.c2s.n -= m;
            obex_rx(&t.srv, tmp, m);
        }
        if (t.s2c.n) {
            size_t m = t.s2c.n < cut ? t.s2c.n : cut;
            uint8_t tmp[500];
            memcpy(tmp, t.s2c.b, m);
            memmove(t.s2c.b, t.s2c.b + m, t.s2c.n - m);
            t.s2c.n -= m;
            obex_client_rx(&t.cli, tmp, m);
        }
    }
}

static void run_all(void) { run_steps(0); }

// Runs until the client has sent n packets, leaving the last one unread.
static void run_until_sent(int n)
{
    for (int i = 0; i < 100000 && t.cli_packets < n; i++) {
        run_steps(1);
    }
    CHECK_EQ(t.cli_packets, n);
}

static bool file_ok(void)
{
    return t.got_len == t.file_len && memcmp(t.got, t.file, t.file_len) == 0;
}

// --- Tests ---

static void test_small(void)
{
    setup(100);
    CHECK(obex_client_put(&t.cli, "Memo.txt", "text/plain", t.file_len, 4096));
    CHECK(obex_client_busy(&t.cli));
    CHECK(!obex_client_put(&t.cli, "x", NULL, 1, 4096));   // busy
    // The Connect: OBEX 1.0, our max packet.
    static const uint8_t conn[] = {0x80, 0x00, 0x07, 0x10, 0x00, 0x10, 0x00};
    CHECK_EQ(t.c2s.n, sizeof(conn));
    CHECK(memcmp(t.c2s.b, conn, sizeof(conn)) == 0);
    run_all();
    CHECK_EQ(t.done, 1);
    CHECK_EQ(t.result, OBEX_CLIENT_OK);
    CHECK_EQ(t.code, 0);
    CHECK(!obex_client_busy(&t.cli));
    CHECK_EQ(t.cli_packets, 3);
    CHECK_EQ(t.cli_ops[0], OBEX_OP_CONNECT);
    CHECK_EQ(t.cli_ops[1], OBEX_OP_PUT | OBEX_FINAL);
    CHECK_EQ(t.cli_ops[2], OBEX_OP_DISCONNECT);
    CHECK_EQ(t.begins, 1);
    CHECK_EQ(t.oks, 1);
    CHECK(strcmp(t.name, "Memo.txt") == 0);
    CHECK(strcmp(t.type, "text/plain") == 0);
    CHECK_EQ(t.length, 100);
    CHECK(file_ok());
    CHECK(!t.srv.connected);
    CHECK_EQ(t.last_progress, 100);

    // No type, empty object.
    setup(0);
    CHECK(obex_client_put(&t.cli, "Empty.pdb", NULL, 0, 4096));
    run_all();
    CHECK_EQ(t.result, OBEX_CLIENT_OK);
    CHECK_EQ(t.oks, 1);
    CHECK(strcmp(t.type, "") == 0);
    CHECK_EQ(t.length, 0);
    CHECK_EQ(t.got_len, 0);

    // Too small a transport.
    CHECK(!obex_client_put(&t.cli, "x", NULL, 1, 200));
}

static void test_big(void)
{
    // Several packets of the server's max, 4096.
    setup(20000);
    CHECK(obex_client_put(&t.cli, "Big.prc", NULL, t.file_len, 4096));
    run_all();
    CHECK_EQ(t.result, OBEX_CLIENT_OK);
    CHECK(file_ok());
    CHECK_EQ(t.cli_max_packet, 4096);
    CHECK_EQ(t.cli_packets, 2 + 5);   // Connect, Disconnect and 5 Puts
    CHECK_EQ(t.progress_calls, 5);
    CHECK_EQ(t.last_progress, 20000);
    for (int i = 1; i < 5; i++) {
        CHECK_EQ(t.cli_ops[i], OBEX_OP_PUT);
    }
    CHECK_EQ(t.cli_ops[5], OBEX_OP_PUT | OBEX_FINAL);

    // The transport's limit is below the peer's.
    setup(20000);
    CHECK(obex_client_put(&t.cli, "Big.prc", NULL, t.file_len, 1000));
    run_all();
    CHECK_EQ(t.result, OBEX_CLIENT_OK);
    CHECK(file_ok());
    CHECK_EQ(t.cli_max_packet, 1000);

    // The peer's max packet is below ours.
    setup(20000);
    t.fake_max = 300;
    CHECK(obex_client_put(&t.cli, "Big.prc", NULL, t.file_len, 4096));
    run_all();
    CHECK_EQ(t.result, OBEX_CLIENT_OK);
    CHECK(file_ok());
    CHECK_EQ(t.cli_max_packet, 300);
    CHECK(t.cli_packets > 60);

    // A peer max under OBEX's smallest is taken as 255.
    setup(3000);
    t.fake_max = 100;
    CHECK(obex_client_put(&t.cli, "Big.prc", NULL, t.file_len, 4096));
    run_all();
    CHECK_EQ(t.result, OBEX_CLIENT_OK);
    CHECK(file_ok());
    CHECK_EQ(t.cli_max_packet, 255);

    // send has no room at first: the packet waits for pump.
    setup(9000);
    t.no_room = 3;
    CHECK(obex_client_put(&t.cli, "Big.prc", NULL, t.file_len, 4096));
    CHECK_EQ(t.c2s.n, 0);
    obex_client_pump(&t.cli);
    obex_client_pump(&t.cli);
    CHECK_EQ(t.c2s.n, 0);
    obex_client_pump(&t.cli);
    CHECK_EQ(t.c2s.n, 7);
    run_all();
    CHECK_EQ(t.done, 1);
    CHECK_EQ(t.result, OBEX_CLIENT_OK);
    CHECK(file_ok());
}

static void test_names(void)
{
    // UTF-8 out, back to UTF-8 at the server: a 2-byte, a 3-byte and a
    // 4-byte character.
    setup(10);
    const char *name = "Caf\xc3\xa9 \xe2\x82\xac \xf0\x9f\x8c\xbc.txt";
    CHECK(obex_client_put(&t.cli, name, "text/plain", t.file_len, 4096));
    run_all();
    CHECK_EQ(t.result, OBEX_CLIENT_OK);
    CHECK(strcmp(t.name, name) == 0);

    uint8_t u[16];
    CHECK_EQ(obex_utf8_to_utf16be("A\xf0\x9f\x8c\xbc", u, sizeof(u)), 8);
    static const uint8_t want[] = {0x00, 0x41, 0xd8, 0x3c, 0xdf, 0x3c, 0x00, 0x00};
    CHECK(memcmp(u, want, 8) == 0);
    // Cut at a whole character: the pair doesn't fit in 6 bytes.
    CHECK_EQ(obex_utf8_to_utf16be("A\xf0\x9f\x8c\xbc", u, 6), 4);
    CHECK(u[0] == 0x00 && u[1] == 0x41 && u[2] == 0 && u[3] == 0);
    // A bad byte and a cut-off sequence become U+FFFD.
    CHECK_EQ(obex_utf8_to_utf16be("\xff" "a\xe2\x82", u, sizeof(u)), 8);
    CHECK(u[0] == 0xff && u[1] == 0xfd && u[2] == 0 && u[3] == 'a' && u[4] == 0xff && u[5] == 0xfd);

    // A long name is cut so the first packet still fits 255 bytes.
    setup(1000);
    t.fake_max = 255;
    char longname[400];
    memset(longname, 'n', sizeof(longname) - 1);
    longname[sizeof(longname) - 1] = 0;
    CHECK(obex_client_put(&t.cli, longname, "application/x-very-long-type-name-for-a-test-of-the-cut",
                          t.file_len, 4096));
    run_all();
    CHECK_EQ(t.result, OBEX_CLIENT_OK);
    CHECK_EQ(strlen(t.name), OBEX_CLIENT_MAX_NAME - 1);
    CHECK(file_ok());
    CHECK_EQ(t.cli_max_packet, 255);
}

static void test_errors(void)
{
    // The server refuses the Put: the code comes back and Disconnect still goes.
    setup(5000);
    t.refuse = OBEX_RSP_FORBIDDEN;
    CHECK(obex_client_put(&t.cli, "No.txt", "text/plain", t.file_len, 4096));
    run_all();
    CHECK_EQ(t.done, 1);
    CHECK_EQ(t.result, OBEX_CLIENT_REFUSED);
    CHECK_EQ(t.code, OBEX_RSP_FORBIDDEN);
    CHECK_EQ(t.cli_ops[t.cli_packets - 1], OBEX_OP_DISCONNECT);
    CHECK(!t.srv.connected);

    // Refused in the middle, after some packets went.
    setup(20000);
    t.fake_max = 1000;
    CHECK(obex_client_put(&t.cli, "Mid.txt", NULL, t.file_len, 4096));
    run_until_sent(4);
    t.srv.put = OBEX_PUT_IDLE;   // the server forgets the Put: a Body with no start
    t.refuse = OBEX_RSP_DATABASE_FULL;
    run_all();
    CHECK_EQ(t.result, OBEX_CLIENT_REFUSED);
    CHECK_EQ(t.code, OBEX_RSP_DATABASE_FULL);

    // The server refuses the Connect: no Disconnect.
    setup(100);
    t.fake_code = OBEX_RSP_UNAVAILABLE;
    CHECK(obex_client_put(&t.cli, "x.txt", NULL, t.file_len, 4096));
    run_all();
    CHECK_EQ(t.result, OBEX_CLIENT_REFUSED);
    CHECK_EQ(t.code, OBEX_RSP_UNAVAILABLE);
    CHECK_EQ(t.cli_packets, 1);

    // A reply with a length under 3 can't be followed.
    setup(100);
    CHECK(obex_client_put(&t.cli, "x.txt", NULL, t.file_len, 4096));
    static const uint8_t junk[] = {0xa0, 0x00, 0x01};
    obex_client_rx(&t.cli, junk, sizeof(junk));
    CHECK_EQ(t.done, 1);
    CHECK_EQ(t.result, OBEX_CLIENT_BAD_REPLY);

    // The read fails after the first packet: Abort, then Disconnect.
    setup(20000);
    t.fail_at = 6000;
    CHECK(obex_client_put(&t.cli, "Bad.prc", NULL, t.file_len, 4096));
    run_all();
    CHECK_EQ(t.result, OBEX_CLIENT_READ_ERROR);
    CHECK_EQ(t.cli_ops[t.cli_packets - 2], OBEX_OP_ABORT);
    CHECK_EQ(t.cli_ops[t.cli_packets - 1], OBEX_OP_DISCONNECT);
    CHECK_EQ(t.ends, 1);
    CHECK_EQ(t.oks, 0);

    // The read fails at once: no Put went, straight to Disconnect.
    setup(20000);
    t.fail_at = 0;
    CHECK(obex_client_put(&t.cli, "Bad.prc", NULL, t.file_len, 4096));
    run_all();
    CHECK_EQ(t.result, OBEX_CLIENT_READ_ERROR);
    CHECK_EQ(t.cli_packets, 2);
    CHECK_EQ(t.cli_ops[1], OBEX_OP_DISCONNECT);

    // The object is shorter than its length.
    setup(20000);
    t.file_len = 10000;
    CHECK(obex_client_put(&t.cli, "Short.prc", NULL, 20000, 4096));
    run_all();
    CHECK_EQ(t.result, OBEX_CLIENT_READ_ERROR);
}

static void test_abort_and_drop(void)
{
    // The platform cancels mid-Put: Abort goes after the reply in hand.
    setup(20000);
    CHECK(obex_client_put(&t.cli, "Stop.prc", NULL, t.file_len, 4096));
    run_until_sent(3);
    obex_client_abort(&t.cli);
    run_all();
    CHECK_EQ(t.done, 1);
    CHECK_EQ(t.result, OBEX_CLIENT_ABORTED);
    CHECK_EQ(t.cli_ops[t.cli_packets - 2], OBEX_OP_ABORT);
    CHECK_EQ(t.cli_ops[t.cli_packets - 1], OBEX_OP_DISCONNECT);
    CHECK_EQ(t.ends, 1);
    CHECK_EQ(t.oks, 0);
    CHECK(t.got_len < t.file_len);

    // Cancelled before the Connect reply: just Disconnect.
    setup(100);
    CHECK(obex_client_put(&t.cli, "Stop.prc", NULL, t.file_len, 4096));
    obex_client_abort(&t.cli);
    run_all();
    CHECK_EQ(t.result, OBEX_CLIENT_ABORTED);
    CHECK_EQ(t.cli_packets, 2);
    CHECK_EQ(t.begins, 0);

    // The transport drops mid-Put.
    setup(20000);
    CHECK(obex_client_put(&t.cli, "Drop.prc", NULL, t.file_len, 4096));
    run_until_sent(3);
    obex_client_reset(&t.cli);
    obex_reset(&t.srv);
    CHECK_EQ(t.done, 1);
    CHECK_EQ(t.result, OBEX_CLIENT_LINK_LOST);
    CHECK(!obex_client_busy(&t.cli));
    CHECK_EQ(t.ends, 1);
    CHECK_EQ(t.oks, 0);
    obex_client_reset(&t.cli);   // idle: nothing more
    CHECK_EQ(t.done, 1);

    // Dropped while only the Disconnect was left: the Put still counts.
    setup(100);
    CHECK(obex_client_put(&t.cli, "Done.txt", NULL, t.file_len, 4096));
    run_until_sent(3);
    CHECK_EQ(t.cli_ops[2], OBEX_OP_DISCONNECT);
    CHECK_EQ(t.done, 0);
    t.c2s.n = t.s2c.n = 0;
    obex_client_reset(&t.cli);
    CHECK_EQ(t.done, 1);
    CHECK_EQ(t.result, OBEX_CLIENT_OK);
}

static void test_name_units(void)
{
    CHECK_EQ(obex_utf16_units(""), 0);
    CHECK_EQ(obex_utf16_units("Memo.txt"), 8);
    // Ü and 日 are one unit each, U+1F600 is two.
    CHECK_EQ(obex_utf16_units("\xc3\x9c\xe6\x97\xa5\xf0\x9f\x98\x80"), 4);
    // A name of exactly OBEX_NAME_UNITS goes whole.
    char name[OBEX_NAME_UNITS + 2];
    memset(name, 'a', OBEX_NAME_UNITS);
    name[OBEX_NAME_UNITS] = 0;
    uint8_t out[2 * OBEX_CLIENT_MAX_NAME];
    CHECK_EQ(obex_utf8_to_utf16be(name, out, sizeof(out)), 2 * OBEX_NAME_UNITS + 2);
    name[OBEX_NAME_UNITS] = 'b';
    name[OBEX_NAME_UNITS + 1] = 0;
    CHECK_EQ(obex_utf16_units(name), OBEX_NAME_UNITS + 1);
    CHECK_EQ(obex_utf8_to_utf16be(name, out, sizeof(out)), 2 * OBEX_NAME_UNITS + 2);
}

void test_obex_client(void)
{
    test_name_units();
    test_small();
    test_big();
    test_names();
    test_errors();
    test_abort_and_drop();
}
