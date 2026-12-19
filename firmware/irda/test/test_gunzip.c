// SPDX-License-Identifier: GPL-3.0-or-later
// gzip replies inflated as they stream (gunzip.c), on a real gzipped
// Wikipedia reply (fixtures/wiki/full-canada-3.json.gz, a Full version
// call for Canada's "Indigenous peoples"), headers with every optional
// part, broken and cut short streams, gzip inside chunked coding, and the
// Full version page made from the reply.
#include <stdlib.h>
#include <string.h>
#include "check.h"
#include "gunzip.h"
#include "httpx.h"
#include "wikiart.h"

#define FIX_SIZE 52996      // the fixture's JSON, inflated

static gz z;

typedef struct {
    uint8_t *buf;
    size_t len, cap;
} sink;

static void take(void *user, const uint8_t *data, size_t n)
{
    sink *s = user;
    if (s->len + n <= s->cap) {
        memcpy(s->buf + s->len, data, n);
    }
    s->len += n;
}

static uint8_t *load(const char *name, size_t *len)
{
    char path[256];
    snprintf(path, sizeof(path), "fixtures/wiki/%s", name);
    FILE *f = fopen(path, "rb");
    if (!f) {
        fprintf(stderr, "can't open %s\n", path);
        *len = 0;
        return NULL;
    }
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *buf = malloc((size_t)n + 1);
    *len = fread(buf, 1, (size_t)n, f);
    fclose(f);
    return buf;
}

// Inflates data fed in pieces of chunk bytes into s. Returns what the last
// gz_feed said.
static bool inflate_all(const uint8_t *data, size_t len, size_t chunk, sink *s)
{
    s->len = 0;
    gz_init(&z, take, s);
    bool ok = true;
    for (size_t i = 0; i < len && ok; i += chunk) {
        ok = gz_feed(&z, data + i, len - i < chunk ? len - i : chunk);
    }
    return ok;
}

static void le32(uint8_t *p, uint32_t v)
{
    for (int i = 0; i < 4; i++) {
        p[i] = (uint8_t)(v >> (8 * i));
    }
}

static void test_fixture(const uint8_t *gzd, size_t gzlen, const uint8_t *want)
{
    static uint8_t buf[FIX_SIZE + 64];
    sink s = {.buf = buf, .cap = sizeof(buf)};
    static const size_t sizes[] = {1, 2, 3, 7, 100, 1000, 4096, 1 << 20};
    for (size_t i = 0; i < sizeof(sizes) / sizeof(sizes[0]); i++) {
        CHECK(inflate_all(gzd, gzlen, sizes[i], &s));
        CHECK(gz_done(&z));
        CHECK(z.error == NULL);
        CHECK_EQ(s.len, FIX_SIZE);
        CHECK(s.len == FIX_SIZE && !memcmp(buf, want, FIX_SIZE));
    }
    CHECK(!memcmp(want, "{\"parse\":", 9));
    // Bytes after the end are left alone.
    uint8_t *more = malloc(gzlen + 5);
    memcpy(more, gzd, gzlen);
    memcpy(more + gzlen, "extra", 5);
    CHECK(inflate_all(more, gzlen + 5, 4096, &s) && gz_done(&z) && s.len == FIX_SIZE);
    free(more);
}

// The fixture's deflate data with a new header: extra field, name,
// comment and header CRC.
static void test_header(const uint8_t *gzd, size_t gzlen, const uint8_t *want)
{
    CHECK_EQ(gzd[3], 0);    // no optional parts in the fixture: deflate data at 10
    uint8_t *g = malloc(gzlen + 64);
    size_t n = 0;
    static const uint8_t head[] = {0x1f, 0x8b, 8, 0x1e, 1, 2, 3, 4, 0, 3, 5, 0, 'a', 'b', 'c', 'd', 'e'};
    memcpy(g, head, sizeof(head));
    n = sizeof(head);
    memcpy(g + n, "name.json", 10);
    n += 10;
    memcpy(g + n, "a comment", 10);
    n += 10;
    uint32_t c = (uint32_t)mz_crc32(0, g, n);
    g[n++] = (uint8_t)c;
    g[n++] = (uint8_t)(c >> 8);
    memcpy(g + n, gzd + 10, gzlen - 10);
    n += gzlen - 10;
    static uint8_t buf[FIX_SIZE + 64];
    sink s = {.buf = buf, .cap = sizeof(buf)};
    for (size_t k = 1; k <= 13; k += 4) {
        CHECK(inflate_all(g, n, k, &s) && gz_done(&z));
        CHECK(s.len == FIX_SIZE && !memcmp(buf, want, FIX_SIZE));
    }
    // A header CRC that doesn't match.
    g[sizeof(head) + 20] ^= 1;
    CHECK(!inflate_all(g, n, 4096, &s) && !gz_done(&z) && z.error);
    g[sizeof(head) + 20] ^= 1;
    // Unknown flags, not gzip, not deflate.
    g[3] |= 0x20;
    CHECK(!inflate_all(g, n, 4096, &s) && z.error);
    g[3] &= (uint8_t)~0x20;
    g[2] = 7;
    CHECK(!inflate_all(g, n, 4096, &s) && z.error);
    CHECK(!inflate_all((const uint8_t *)"{\"a\":1}", 7, 3, &s) && z.error && s.len == 0);
    free(g);
}

static void test_broken(const uint8_t *gzd, size_t gzlen)
{
    static uint8_t buf[FIX_SIZE + 64];
    sink s = {.buf = buf, .cap = sizeof(buf)};
    uint8_t *g = malloc(gzlen);
    // A byte changed in the middle: bad deflate data or a CRC that doesn't match.
    memcpy(g, gzd, gzlen);
    g[gzlen / 2] ^= 0x55;
    inflate_all(g, gzlen, 1000, &s);
    CHECK(!gz_done(&z) && z.error);
    // The trailer's CRC and length.
    memcpy(g, gzd, gzlen);
    g[gzlen - 8] ^= 1;
    CHECK(!inflate_all(g, gzlen, 1000, &s) && !gz_done(&z));
    CHECK(z.error && !strcmp(z.error, "CRC doesn't match"));
    memcpy(g, gzd, gzlen);
    le32(g + gzlen - 4, FIX_SIZE + 1);
    CHECK(!inflate_all(g, gzlen, 1, &s) && !gz_done(&z));
    CHECK(z.error && !strcmp(z.error, "length doesn't match"));
    // Cut short in the trailer, in the data and in the header: no error, not done.
    static const size_t cuts[] = {3, 8, 500, 5000};
    for (size_t i = 0; i < sizeof(cuts) / sizeof(cuts[0]); i++) {
        CHECK(inflate_all(gzd, gzlen - cuts[i], 777, &s));
        CHECK(!gz_done(&z) && !z.error);
        CHECK(cuts[i] <= 8 ? s.len == FIX_SIZE : s.len < FIX_SIZE);
    }
    CHECK(inflate_all(gzd, 6, 1, &s) && !gz_done(&z) && !z.error && s.len == 0);
    free(g);
}

// gzip inside chunked coding, as Wikimedia sends it: the chunks undone
// first, then inflated.
static void test_chunked(const uint8_t *gzd, size_t gzlen, const uint8_t *want)
{
    size_t cap = gzlen * 2 + 1024, n = 0;
    uint8_t *wire = malloc(cap);
    for (size_t i = 0; i < gzlen;) {
        size_t k = gzlen - i < 3001 ? gzlen - i : 3001;
        n += (size_t)snprintf((char *)wire + n, cap - n, "%zx\r\n", k);
        memcpy(wire + n, gzd + i, k);
        n += k;
        memcpy(wire + n, "\r\n", 2);
        n += 2;
        i += k;
    }
    memcpy(wire + n, "0\r\n\r\n", 5);
    n += 5;
    static uint8_t buf[FIX_SIZE + 64];
    sink s = {.buf = buf, .cap = sizeof(buf)};
    gz_init(&z, take, &s);
    httpx_chunk ch;
    httpx_chunk_init(&ch);
    uint8_t piece[333];
    bool ok = true;
    for (size_t i = 0; i < n && ok; i += sizeof(piece)) {
        size_t k = n - i < sizeof(piece) ? n - i : sizeof(piece);
        memcpy(piece, wire + i, k);
        size_t d = httpx_chunk_feed(&ch, piece, k);
        ok = !ch.bad && gz_feed(&z, piece, d);
    }
    CHECK(ok && ch.done && gz_done(&z));
    CHECK(s.len == FIX_SIZE && !memcmp(buf, want, FIX_SIZE));
    free(wire);
}

// The Full version page from the fixture.
static void test_full(const uint8_t *gzd, size_t gzlen)
{
    static wa_article a;
    static wa_sec secs[4];
    memset(&a, 0, sizeof(a));
    strcpy(a.title, "Canada");
    static const char *const lines[] = {"Etymology", "History", "Indigenous peoples", "European colonization"};
    for (int i = 0; i < 4; i++) {
        memset(&secs[i], 0, sizeof(secs[i]));
        secs[i].index = (uint16_t)(i + 1);
        snprintf(secs[i].line, sizeof(secs[i].line), "%s", lines[i]);
    }
    a.sec = secs;
    a.nsec = 4;
    static hf f;
    static wa_full x;
    static char body[1 << 17];
    wp_buf b;
    wp_ctx c = {.mode = URLX_GO, .lang = "en"};
    for (int pass = 0; pass < 2; pass++) {
        // The second time in a page too small for it.
        wp_buf_init(&b, body, pass ? WA_FULL_SLACK + 4096 : sizeof(body));
        wa_full_start(&x, &f, &a, 3, &c, false, 160, &b);
        gz_init(&z, NULL, NULL);
        static uint8_t buf[FIX_SIZE + 64];
        sink s = {.buf = buf, .cap = sizeof(buf)};
        CHECK(inflate_all(gzd, gzlen, 4096, &s) && gz_done(&z));
        jx_feed(&x.j, buf, s.len < sizeof(buf) ? s.len : sizeof(buf));
        wa_full_end(&x, &a, 3, &c);
        CHECK(x.any && !x.error[0]);
        CHECK(!b.full);
        CHECK(!strcmp(b.title, "Canada: Indigenous peoples (full)"));
        CHECK(strstr(body, "<h3>Indigenous peoples</h3>") != NULL);
        CHECK(strstr(body, "Paleo-Indian</a>") != NULL);
        CHECK(strstr(body, "pollen_section=3\">Short version</a>") != NULL);
        // References and their marks, edit links and styles are gone.
        CHECK(strstr(body, "cite_note") == NULL);
        CHECK(strstr(body, "[1]") == NULL);
        CHECK(strstr(body, "[edit]") == NULL);
        CHECK(strstr(body, "mw-parser-output") == NULL);
        if (pass) {
            CHECK(x.cut);
            CHECK(strstr(body, "didn't fit") != NULL);
        } else {
            CHECK(!x.cut);
            CHECK(strstr(body, "missing and murdered Indigenous women</a>.</p>") != NULL);
        }
    }
    // An error reply.
    wp_buf_init(&b, body, sizeof(body));
    wa_full_start(&x, &f, &a, 9, &c, false, 160, &b);
    static const char err[] = "{\"error\":{\"code\":\"nosuchsection\",\"info\":\"There is no section 9.\"}}";
    jx_feed(&x.j, (const uint8_t *)err, sizeof(err) - 1);
    CHECK(!x.any && !strcmp(x.error, "nosuchsection"));
    CHECK(!strcmp(b.title, "Canada (full)"));
}

void test_gunzip(void)
{
    size_t gzlen;
    uint8_t *gzd = load("full-canada-3.json.gz", &gzlen);
    CHECK(gzd != NULL && gzlen > 1000);
    if (!gzd) {
        return;
    }
    // What it inflates to, checked against its own CRC by gz_done.
    uint8_t *want = malloc(FIX_SIZE + 64);
    sink s = {.buf = want, .cap = FIX_SIZE + 64};
    CHECK(inflate_all(gzd, gzlen, gzlen, &s) && gz_done(&z) && s.len == FIX_SIZE);
    test_fixture(gzd, gzlen, want);
    test_header(gzd, gzlen, want);
    test_broken(gzd, gzlen);
    test_chunked(gzd, gzlen, want);
    test_full(gzd, gzlen);
    free(want);
    free(gzd);
}
