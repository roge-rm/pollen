// SPDX-License-Identifier: GPL-3.0-or-later
// OBEX server on its own: packets fed as a byte stream in odd slices, the
// replies and the Put callbacks checked.
#include <stdbool.h>
#include <string.h>
#include "check.h"
#include "obex.h"

typedef struct fake {
    uint8_t out[1024];     // reply bytes sent
    size_t out_len;
    int abandons;
    int begins, ends, oks, connects, discs;
    int refuse;            // put_begin's answer
    int ready;             // put_ready's answer
    int ready_calls;
    int begin_waits;       // put_begin answers OBEX_WAIT this many times
    bool full;             // send has no room
    char name[OBEX_MAX_NAME];
    char type[OBEX_MAX_TYPE];
    int64_t length;
    uint8_t data[16384];
    size_t data_len;
    bool last_ok;
} fake;

static fake f;
static obex o;

static bool f_send(void *u, const uint8_t *d, size_t n)
{
    (void)u;
    if (f.full) {
        return false;
    }
    if (f.out_len + n <= sizeof(f.out)) {
        memcpy(f.out + f.out_len, d, n);
        f.out_len += n;
    }
    return true;
}

static void f_connect(void *u, uint8_t v, uint16_t m) { (void)u; (void)v; (void)m; f.connects++; }
static void f_disconnect(void *u) { (void)u; f.discs++; }

static int f_begin(void *u, const char *name, const char *type, int64_t length)
{
    (void)u;
    if (f.begin_waits) {
        f.begin_waits--;
        return OBEX_WAIT;
    }
    f.begins++;
    strcpy(f.name, name);
    strcpy(f.type, type);
    f.length = length;
    if (!f.refuse) {
        f.data_len = 0;
    }
    return f.refuse;
}

static void f_data(void *u, const uint8_t *d, size_t n)
{
    (void)u;
    CHECK(n > 0);
    if (f.data_len + n <= sizeof(f.data)) {
        memcpy(f.data + f.data_len, d, n);
        f.data_len += n;
    }
}

static void f_end(void *u, bool ok)
{
    (void)u;
    f.ends++;
    f.oks += ok;
    f.last_ok = ok;
}

static void f_abandon(void *u) { (void)u; f.abandons++; }

static int f_ready(void *u)
{
    (void)u;
    f.ready_calls++;
    return f.ready;
}

static const obex_ops ops = {
    .send = f_send, .connect = f_connect, .disconnect = f_disconnect,
    .put_begin = f_begin, .put_data = f_data, .put_end = f_end, .put_ready = f_ready, .put_abandon = f_abandon,
};

static void reset(void)
{
    memset(&f, 0, sizeof(f));
    obex_init(&o, &ops, NULL);
}

// Feeds p in slices of the given sizes, round and round.
static void feed(const uint8_t *p, size_t n, const size_t *cuts, int ncuts)
{
    size_t off = 0;
    for (int i = 0; off < n; i++) {
        size_t k = ncuts ? cuts[i % ncuts] : n;
        if (k > n - off) {
            k = n - off;
        }
        obex_rx(&o, p + off, k);
        off += k;
    }
}

static void feed_all(const uint8_t *p, size_t n) { feed(p, n, NULL, 0); }

// Takes the replies sent so far.
static size_t take_out(uint8_t *buf)
{
    size_t n = f.out_len;
    memcpy(buf, f.out, n);
    f.out_len = 0;
    return n;
}

#define EXPECT_OUT(...) do { \
    static const uint8_t want_[] = {__VA_ARGS__}; \
    uint8_t got_[1024]; \
    size_t n_ = take_out(got_); \
    CHECK_EQ(n_, sizeof(want_)); \
    CHECK(n_ == sizeof(want_) && memcmp(got_, want_, n_) == 0); \
} while (0)

// --- A small packet builder ---

typedef struct pkt { uint8_t b[8192]; size_t n; } pkt;

static void p_begin(pkt *p, uint8_t op)
{
    p->b[0] = op;
    p->n = 3;
}

static void p_bytes(pkt *p, uint8_t hi, const void *v, size_t n)
{
    p->b[p->n] = hi;
    p->b[p->n + 1] = (uint8_t)((n + 3) >> 8);
    p->b[p->n + 2] = (uint8_t)(n + 3);
    memcpy(p->b + p->n + 3, v, n);
    p->n += 3 + n;
}

// Name from ASCII, as UTF-16BE with a NUL.
static void p_name(pkt *p, const char *s)
{
    uint8_t u[1024];
    size_t k = 0;
    for (; *s; s++) {
        u[k++] = 0;
        u[k++] = (uint8_t)*s;
    }
    u[k++] = 0;
    u[k++] = 0;
    p_bytes(p, OBEX_HI_NAME, u, k);
}

static void p_u32(pkt *p, uint8_t hi, uint32_t v)
{
    uint8_t *b = p->b + p->n;
    b[0] = hi;
    b[1] = (uint8_t)(v >> 24);
    b[2] = (uint8_t)(v >> 16);
    b[3] = (uint8_t)(v >> 8);
    b[4] = (uint8_t)v;
    p->n += 5;
}

static void p_end(pkt *p)
{
    p->b[1] = (uint8_t)(p->n >> 8);
    p->b[2] = (uint8_t)p->n;
}

static void connect_tx(void)
{
    // A Palm T|X's own Connect: OBEX 1.0, no flags, max packet 4090.
    static const uint8_t c[] = {0x80, 0x00, 0x07, 0x10, 0x00, 0x0f, 0xfa};
    feed_all(c, sizeof(c));
}

// --- Tests ---

static void test_connect(void)
{
    reset();
    // One byte at a time, as SDUs might split it.
    static const uint8_t c[] = {0x80, 0x00, 0x07, 0x10, 0x00, 0x0f, 0xfa};
    static const size_t one[] = {1};
    feed(c, sizeof(c), one, 1);
    EXPECT_OUT(0xa0, 0x00, 0x07, 0x10, 0x00, 0x10, 0x00);
    CHECK(o.connected);
    CHECK_EQ(o.peer_max, 4090);
    CHECK_EQ(o.peer_version, 0x10);
    CHECK_EQ(f.connects, 1);

    // Disconnect.
    static const uint8_t d[] = {0x81, 0x00, 0x03};
    feed_all(d, sizeof(d));
    EXPECT_OUT(0xa0, 0x00, 0x03);
    CHECK(!o.connected);
    CHECK_EQ(f.discs, 1);

    // Too short to be a Connect.
    static const uint8_t s[] = {0x80, 0x00, 0x05, 0x10, 0x00};
    feed_all(s, sizeof(s));
    EXPECT_OUT(0xc0, 0x00, 0x03);
    CHECK(!o.connected);

    // A Target asks for a service we don't have.
    pkt p;
    p_begin(&p, OBEX_OP_CONNECT);
    p.b[3] = 0x10; p.b[4] = 0; p.b[5] = 0x02; p.b[6] = 0x00;
    p.n = 7;
    p_bytes(&p, OBEX_HI_TARGET, "IRMC-SYNC", 9);
    p_end(&p);
    feed_all(p.b, p.n);
    EXPECT_OUT(0xd3, 0x00, 0x03);
    CHECK(!o.connected);
}

static void test_put(void)
{
    reset();
    connect_tx();
    f.out_len = 0;
    static uint8_t file[1500];
    for (size_t i = 0; i < sizeof(file); i++) {
        file[i] = (uint8_t)(i * 13 + 1);
    }
    // Headers only, then two body packets, then End-of-Body; one stream fed
    // in slices that cut headers and lengths apart.
    static uint8_t stream[4096];
    size_t sn = 0;
    pkt p;
    p_begin(&p, OBEX_OP_PUT);
    p_u32(&p, OBEX_HI_CONNECTION, 1);
    p_name(&p, "Memo 1.txt");
    p_bytes(&p, OBEX_HI_TYPE, "text/plain", 11);
    p_u32(&p, OBEX_HI_LENGTH, sizeof(file));
    p_end(&p);
    memcpy(stream + sn, p.b, p.n);
    sn += p.n;
    size_t sizes[3] = {500, 600, 400};
    size_t off = 0;
    for (int i = 0; i < 3; i++) {
        p_begin(&p, i < 2 ? OBEX_OP_PUT : OBEX_OP_PUT | OBEX_FINAL);
        p_bytes(&p, i < 2 ? OBEX_HI_BODY : OBEX_HI_END_OF_BODY, file + off, sizes[i]);
        p_end(&p);
        memcpy(stream + sn, p.b, p.n);
        sn += p.n;
        off += sizes[i];
    }
    static const size_t cuts[] = {1, 2, 7, 61, 13, 3, 255};
    feed(stream, sn, cuts, 7);
    EXPECT_OUT(0x90, 0x00, 0x03, 0x90, 0x00, 0x03, 0x90, 0x00, 0x03, 0xa0, 0x00, 0x03);
    CHECK_EQ(f.begins, 1);
    CHECK(strcmp(f.name, "Memo 1.txt") == 0);
    CHECK(strcmp(f.type, "text/plain") == 0);
    CHECK_EQ(f.length, 1500);
    CHECK_EQ(f.data_len, sizeof(file));
    CHECK(memcmp(f.data, file, sizeof(file)) == 0);
    CHECK_EQ(f.ends, 1);
    CHECK(f.last_ok);
    CHECK_EQ(o.puts_ok, 1);
    CHECK_EQ(o.put, OBEX_PUT_IDLE);
    // put_ready asked for the two Continues after the body began and the end.
    CHECK_EQ(f.ready_calls, 3);

    // A single packet Put with an empty End-of-Body is an empty file, and no
    // Name or Type is fine.
    p_begin(&p, OBEX_OP_PUT | OBEX_FINAL);
    p_bytes(&p, OBEX_HI_END_OF_BODY, "", 0);
    p_end(&p);
    feed_all(p.b, p.n);
    EXPECT_OUT(0xa0, 0x00, 0x03);
    CHECK_EQ(f.begins, 2);
    CHECK(strcmp(f.name, "") == 0);
    CHECK(strcmp(f.type, "") == 0);
    CHECK_EQ(f.length, -1);
    CHECK_EQ(f.data_len, 0);
    CHECK_EQ(f.ends, 2);
    CHECK_EQ(f.oks, 2);

    // A Put with no body is a delete: refused, nothing begun.
    p_begin(&p, OBEX_OP_PUT | OBEX_FINAL);
    p_name(&p, "old.txt");
    p_end(&p);
    feed_all(p.b, p.n);
    EXPECT_OUT(0xc3, 0x00, 0x03);
    CHECK_EQ(f.begins, 2);
    CHECK_EQ(f.ends, 2);
}

static void test_name(void)
{
    // "Ü日" then U+1F600 as a surrogate pair, then ".t".
    static const uint8_t n1[] = {0x00, 0xdc, 0x65, 0xe5, 0xd8, 0x3d, 0xde, 0x00,
                                 0x00, '.', 0x00, 't', 0x00, 0x00, 0x00, 'x'};
    char out[64];
    size_t k = obex_utf16be_to_utf8(n1, sizeof(n1), out, sizeof(out));
    static const char want[] = "\xc3\x9c\xe6\x97\xa5\xf0\x9f\x98\x80.t";
    CHECK_EQ(k, sizeof(want) - 1);
    CHECK(strcmp(out, want) == 0);
    // Cut at a whole character: 7 bytes of room takes Ü and 日 (5 bytes)
    // but not the 4-byte one.
    k = obex_utf16be_to_utf8(n1, sizeof(n1), out, 7);
    CHECK_EQ(k, 5);
    CHECK(strcmp(out, "\xc3\x9c\xe6\x97\xa5") == 0);
    // A lone surrogate, and an odd byte at the end.
    static const uint8_t n2[] = {0xdc, 0x00, 0x00, 'a', 0xd8, 0x00, 0x00, 'b', 0x00};
    k = obex_utf16be_to_utf8(n2, sizeof(n2), out, sizeof(out));
    CHECK(strcmp(out, "\xef\xbf\xbd" "a" "\xef\xbf\xbd" "b") == 0);
    CHECK_EQ(k, 8);

    // Through a Put: the name reaches put_begin as UTF-8.
    reset();
    connect_tx();
    f.out_len = 0;
    pkt p;
    p_begin(&p, OBEX_OP_PUT | OBEX_FINAL);
    p_bytes(&p, OBEX_HI_NAME, n1, 14);
    p_bytes(&p, OBEX_HI_END_OF_BODY, "hi", 2);
    p_end(&p);
    feed_all(p.b, p.n);
    EXPECT_OUT(0xa0, 0x00, 0x03);
    CHECK(strcmp(f.name, want) == 0);
    CHECK_EQ(f.data_len, 2);

    // A long name is cut to fit.
    char longname[400];
    memset(longname, 'a', sizeof(longname) - 1);
    longname[sizeof(longname) - 1] = 0;
    p_begin(&p, OBEX_OP_PUT | OBEX_FINAL);
    p_name(&p, longname);
    p_bytes(&p, OBEX_HI_END_OF_BODY, "x", 1);
    p_end(&p);
    feed_all(p.b, p.n);
    EXPECT_OUT(0xa0, 0x00, 0x03);
    CHECK_EQ(strlen(f.name), OBEX_MAX_NAME - 1);
}

static void test_abort(void)
{
    reset();
    connect_tx();
    f.out_len = 0;
    pkt p;
    p_begin(&p, OBEX_OP_PUT);
    p_name(&p, "app.prc");
    p_bytes(&p, OBEX_HI_BODY, "abcdef", 6);
    p_end(&p);
    feed_all(p.b, p.n);
    EXPECT_OUT(0x90, 0x00, 0x03);
    CHECK_EQ(f.begins, 1);
    static const uint8_t a[] = {0xff, 0x00, 0x03};
    feed_all(a, sizeof(a));
    EXPECT_OUT(0xa0, 0x00, 0x03);
    CHECK_EQ(f.ends, 1);
    CHECK(!f.last_ok);
    CHECK_EQ(o.puts_failed, 1);
    CHECK_EQ(o.put, OBEX_PUT_IDLE);
    // Abort with nothing under way is answered too.
    feed_all(a, sizeof(a));
    EXPECT_OUT(0xa0, 0x00, 0x03);
    CHECK_EQ(f.ends, 1);

    // Abort while a reply is held drops it and answers the Abort.
    f.ready = OBEX_WAIT;
    feed_all(p.b, p.n);
    CHECK_EQ(f.out_len, 0);
    CHECK(obex_waiting(&o));
    feed_all(a, sizeof(a));
    EXPECT_OUT(0xa0, 0x00, 0x03);
    CHECK(!obex_waiting(&o));
    CHECK_EQ(f.ends, 2);
    CHECK(!f.last_ok);
}

static void test_refused(void)
{
    reset();
    connect_tx();
    f.out_len = 0;
    // Unknown opcode, Get and SetPath.
    static const uint8_t u[] = {0x10, 0x00, 0x03};
    feed_all(u, sizeof(u));
    EXPECT_OUT(0xd1, 0x00, 0x03);
    pkt p;
    p_begin(&p, 0x83);
    p_name(&p, "x");
    p_end(&p);
    feed_all(p.b, p.n);
    EXPECT_OUT(0xd1, 0x00, 0x03);
    static const uint8_t sp[] = {0x85, 0x00, 0x05, 0x02, 0x00};
    feed_all(sp, sizeof(sp));
    EXPECT_OUT(0xd1, 0x00, 0x03);

    // put_begin refuses: its code goes back, no data or end.
    f.refuse = OBEX_RSP_DATABASE_FULL;
    p_begin(&p, OBEX_OP_PUT | OBEX_FINAL);
    p_name(&p, "big.prc");
    p_bytes(&p, OBEX_HI_END_OF_BODY, "abc", 3);
    p_end(&p);
    feed_all(p.b, p.n);
    EXPECT_OUT(0xe0, 0x00, 0x03);
    CHECK_EQ(f.begins, 1);
    CHECK_EQ(f.data_len, 0);
    CHECK_EQ(f.ends, 0);
    f.refuse = 0;

    // A header running past its packet.
    static const uint8_t bad[] = {0x82, 0x00, 0x08, 0x48, 0x00, 0x09, 'a', 'b'};
    feed_all(bad, sizeof(bad));
    EXPECT_OUT(0xc0, 0x00, 0x03);
    CHECK_EQ(f.begins, 1);

    // A length under 3 isn't a packet.
    static const uint8_t junk[] = {0x82, 0x00, 0x01};
    feed_all(junk, sizeof(junk));
    EXPECT_OUT(0xc0, 0x00, 0x03);
    // And things carry on after.
    feed_all(u, sizeof(u));
    EXPECT_OUT(0xd1, 0x00, 0x03);
}

static void test_oversized(void)
{
    reset();
    connect_tx();
    f.out_len = 0;
    pkt p;
    p_begin(&p, OBEX_OP_PUT);
    p_name(&p, "a.prc");
    p_bytes(&p, OBEX_HI_BODY, "123", 3);
    p_end(&p);
    feed_all(p.b, p.n);
    EXPECT_OUT(0x90, 0x00, 0x03);
    // 5000 bytes, more than we offered: skipped, refused, Put ended.
    static uint8_t big[5000];
    memset(big, 0x55, sizeof(big));
    big[0] = 0x02;
    big[1] = 5000 >> 8;
    big[2] = 5000 & 0xff;
    big[3] = OBEX_HI_BODY;
    big[4] = 4997 >> 8;
    big[5] = 4997 & 0xff;
    static const size_t cuts[] = {61, 2, 1000};
    feed(big, sizeof(big), cuts, 3);
    EXPECT_OUT(0xcd, 0x00, 0x03);
    CHECK_EQ(f.ends, 1);
    CHECK(!f.last_ok);
    CHECK_EQ(f.data_len, 3);
    // One the full size we offered is fine.
    p_begin(&p, OBEX_OP_PUT | OBEX_FINAL);
    p_name(&p, "b");
    p_bytes(&p, OBEX_HI_END_OF_BODY, big, OBEX_MAX_PACKET - p.n - 3);
    p_end(&p);
    CHECK_EQ(p.n, OBEX_MAX_PACKET);
    feed_all(p.b, p.n);
    EXPECT_OUT(0xa0, 0x00, 0x03);
    CHECK_EQ(f.oks, 1);
}

static void test_drop(void)
{
    reset();
    connect_tx();
    f.out_len = 0;
    pkt p;
    p_begin(&p, OBEX_OP_PUT);
    p_name(&p, "c.vcf");
    p_bytes(&p, OBEX_HI_BODY, "BEGIN:VCARD", 11);
    p_end(&p);
    feed_all(p.b, p.n);
    // Half of the next packet, then the link goes.
    feed(p.b, 10, NULL, 0);
    obex_reset(&o);
    CHECK_EQ(f.ends, 1);
    CHECK(!f.last_ok);
    CHECK(!o.connected);
    CHECK_EQ(o.have, 0);
    obex_reset(&o);
    CHECK_EQ(f.ends, 1);
    // A fresh stream starts clean.
    f.out_len = 0;
    connect_tx();
    EXPECT_OUT(0xa0, 0x00, 0x07, 0x10, 0x00, 0x10, 0x00);
}

static void test_wait(void)
{
    reset();
    connect_tx();
    f.out_len = 0;
    pkt p;
    p_begin(&p, OBEX_OP_PUT);
    p_name(&p, "d.txt");
    p_bytes(&p, OBEX_HI_BODY, "one", 3);
    p_end(&p);
    f.ready = OBEX_WAIT;
    feed_all(p.b, p.n);
    CHECK_EQ(f.out_len, 0);
    obex_resume(&o);
    CHECK_EQ(f.out_len, 0);
    f.ready = 0;
    obex_resume(&o);
    EXPECT_OUT(0x90, 0x00, 0x03);
    obex_resume(&o);
    CHECK_EQ(f.out_len, 0);

    // The last packet waits for the file to close, then the storage fails.
    p_begin(&p, OBEX_OP_PUT | OBEX_FINAL);
    p_bytes(&p, OBEX_HI_END_OF_BODY, "two", 3);
    p_end(&p);
    f.ready = OBEX_WAIT;
    feed_all(p.b, p.n);
    CHECK_EQ(f.ends, 1);
    CHECK(f.last_ok);
    CHECK_EQ(f.out_len, 0);
    f.ready = OBEX_RSP_INTERNAL_ERROR;
    obex_resume(&o);
    EXPECT_OUT(0xd0, 0x00, 0x03);
    CHECK_EQ(f.ends, 1);
    CHECK_EQ(o.puts_failed, 1);
    CHECK_EQ(o.puts_ok, 0);
    CHECK(memcmp(f.data, "onetwo", 6) == 0);

    // A failing put_ready mid-Put ends it as failed.
    f.ready = OBEX_RSP_DATABASE_FULL;
    p_begin(&p, OBEX_OP_PUT);
    p_bytes(&p, OBEX_HI_BODY, "x", 1);
    p_end(&p);
    feed_all(p.b, p.n);
    EXPECT_OUT(0xe0, 0x00, 0x03);
    CHECK_EQ(f.ends, 2);
    CHECK(!f.last_ok);

    // A Put while a reply is held is out of turn.
    f.ready = OBEX_WAIT;
    feed_all(p.b, p.n);
    CHECK(obex_waiting(&o));
    feed_all(p.b, p.n);
    EXPECT_OUT(0xc0, 0x00, 0x03);
    CHECK(!obex_waiting(&o));
    CHECK_EQ(f.ends, 3);
    CHECK(!f.last_ok);
}

// The transport has no room: replies are held and go in order later.
static void test_no_room(void)
{
    reset();
    f.full = true;
    connect_tx();
    static const uint8_t u[] = {0x10, 0x00, 0x03};
    feed_all(u, sizeof(u));
    CHECK_EQ(f.out_len, 0);
    CHECK_EQ(o.out_len, 10);
    obex_resume(&o);
    CHECK_EQ(f.out_len, 0);
    f.full = false;
    obex_resume(&o);
    EXPECT_OUT(0xa0, 0x00, 0x07, 0x10, 0x00, 0x10, 0x00, 0xd1, 0x00, 0x03);
    CHECK_EQ(o.out_len, 0);
    // A held reply is dropped with the stream.
    f.full = true;
    feed_all(u, sizeof(u));
    obex_reset(&o);
    f.full = false;
    obex_resume(&o);
    CHECK_EQ(f.out_len, 0);
}

// put_begin can't take it yet: the packet is held and run again.
static void test_begin_wait(void)
{
    reset();
    connect_tx();
    f.out_len = 0;
    pkt p;
    p_begin(&p, OBEX_OP_PUT);
    p_name(&p, "e.txt");
    p_bytes(&p, OBEX_HI_BODY, "abc", 3);
    p_end(&p);
    f.begin_waits = 2;
    feed_all(p.b, p.n);
    CHECK_EQ(f.out_len, 0);
    CHECK(obex_waiting(&o));
    CHECK_EQ(f.begins, 0);
    obex_resume(&o);
    CHECK_EQ(f.out_len, 0);
    obex_resume(&o);
    EXPECT_OUT(0x90, 0x00, 0x03);
    CHECK(!obex_waiting(&o));
    CHECK_EQ(f.begins, 1);
    CHECK(strcmp(f.name, "e.txt") == 0);
    CHECK_EQ(f.data_len, 3);
    CHECK(memcmp(f.data, "abc", 3) == 0);
    static const uint8_t a[] = {0xff, 0x00, 0x03};
    feed_all(a, sizeof(a));
    EXPECT_OUT(0xa0, 0x00, 0x03);
    CHECK_EQ(f.ends, 1);

    // An Abort while held: answered, nothing begun or ended.
    f.begin_waits = 1;
    feed_all(p.b, p.n);
    CHECK(obex_waiting(&o));
    feed_all(a, sizeof(a));
    EXPECT_OUT(0xa0, 0x00, 0x03);
    CHECK(!obex_waiting(&o));
    obex_resume(&o);
    CHECK_EQ(f.out_len, 0);
    CHECK_EQ(f.begins, 1);
    CHECK_EQ(f.ends, 1);
    CHECK_EQ(f.abandons, 1);

    // A Put while held is out of turn.
    f.begin_waits = 1;
    feed_all(p.b, p.n);
    static const size_t cuts[] = {2};
    feed(p.b, p.n, cuts, 1);
    EXPECT_OUT(0xc0, 0x00, 0x03);
    CHECK_EQ(f.begins, 1);
    CHECK_EQ(o.put, OBEX_PUT_IDLE);
}

void test_obex(void)
{
    test_no_room();
    test_begin_wait();
    test_connect();
    test_put();
    test_name();
    test_abort();
    test_refused();
    test_oversized();
    test_drop();
    test_wait();
}
