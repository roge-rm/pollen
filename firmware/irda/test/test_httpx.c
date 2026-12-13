// SPDX-License-Identifier: GPL-3.0-or-later
// The web proxy's HTTP pieces: heads, headers, chunks, cookies, forms.
#include <string.h>
#include "check.h"
#include "httpx.h"

static void test_heads(void)
{
    const char *r = "HTTP/1.1 302 Found\r\nLocation: /x \r\nSet-Cookie: a=1; Secure\r\n"
                    "Content-Type: text/html; charset=\"ISO-8859-1\"\r\nbad line\r\n\r\nbody";
    size_t hl = httpx_head_len(r, strlen(r));
    CHECK_EQ(hl, strlen(r) - 4);
    CHECK_EQ(httpx_head_len(r, 20), 0);
    CHECK_EQ(httpx_head_len("HTTP/1.0 200 OK\n\nx", 18), 17);
    CHECK_EQ(httpx_status(r, hl), 302);
    CHECK_EQ(httpx_status("HTTP/1.1 2x0 OK\r\n\r\n", 19), -1);
    CHECK_EQ(httpx_status("ICY 200 OK\r\n\r\n", 14), -1);

    size_t pos = 0, nl, vl;
    const char *n, *v;
    CHECK(httpx_next_header(r, hl, &pos, &n, &nl, &v, &vl));
    CHECK(httpx_is(n, nl, "location"));
    CHECK_EQ(vl, 2);
    CHECK(!strncmp(v, "/x", 2));
    CHECK(httpx_next_header(r, hl, &pos, &n, &nl, &v, &vl));
    CHECK(httpx_is(n, nl, "Set-Cookie"));
    CHECK(httpx_next_header(r, hl, &pos, &n, &nl, &v, &vl));
    char type[32], cs[16];
    httpx_ctype(v, vl, type, sizeof(type), cs, sizeof(cs));
    CHECK(!strcmp(type, "text/html"));
    CHECK(!strcmp(cs, "ISO-8859-1"));
    CHECK(httpx_is_html(type));
    CHECK(!httpx_next_header(r, hl, &pos, &n, &nl, &v, &vl));

    httpx_ctype("Application/XHTML+xml", 21, type, sizeof(type), cs, sizeof(cs));
    CHECK(httpx_is_html(type));
    CHECK_EQ(cs[0], 0);
    httpx_ctype("image/png", 9, type, sizeof(type), cs, sizeof(cs));
    CHECK(!httpx_is_html(type));

    char m[8];
    const char *t;
    size_t tl;
    const char *q = "GET http://h.com/a?b HTTP/1.0\r\nHost: h.com\r\n\r\n";
    CHECK(httpx_request_line(q, strlen(q), m, sizeof(m), &t, &tl));
    CHECK(!strcmp(m, "GET"));
    CHECK_EQ(tl, 16);
    CHECK(!strncmp(t, "http://h.com/a?b", tl));
    CHECK(!httpx_request_line("get / HTTP/1.0", 14, m, sizeof(m), &t, &tl));
    CHECK(!httpx_request_line("CONNECTXX h:443", 15, m, 8, &t, &tl));
}

static void test_info(void)
{
    // 103 and 100 heads before the real one, in pieces.
    char b[256];
    strcpy(b, "HTTP/1.1 103 Early Hints\r\nLink: </a.css>\r\n\r\nHTTP/1.1 100 Continue\r\n\r\nHTTP/1.1 2");
    size_t len = strlen(b);
    int skipped = 0;
    CHECK_EQ(httpx_skip_info(b, &len, &skipped, 8), 0);
    CHECK_EQ(skipped, 2);
    CHECK(!strcmp(b, "HTTP/1.1 2"));
    strcat(b, "00 OK\r\nA: b\r\n\r\nbody");
    len = strlen(b);
    CHECK_EQ(httpx_skip_info(b, &len, &skipped, 8), (long)strlen(b) - 4);
    CHECK_EQ(skipped, 2);
    CHECK_EQ(httpx_status(b, len), 200);
    // A 404 is the reply, not skipped.
    strcpy(b, "HTTP/1.0 404 No\r\n\r\n");
    len = strlen(b);
    skipped = 0;
    CHECK_EQ(httpx_skip_info(b, &len, &skipped, 8), (long)len);
    CHECK_EQ(skipped, 0);
    // Endless 1xx heads stop at the cap.
    strcpy(b, "HTTP/1.1 100 A\r\n\r\nHTTP/1.1 100 A\r\n\r\nHTTP/1.1 100 A\r\n\r\n");
    len = strlen(b);
    skipped = 0;
    CHECK_EQ(httpx_skip_info(b, &len, &skipped, 2), -1);
}

static void test_cookies(void)
{
    char out[128];
    const char *c = "id=abc; Domain=.x.com; Path=/; Secure; HttpOnly; SameSite=None; Expires=Wed, 1 Jan 2031 00:00:00 GMT";
    size_t n = httpx_cookie_clean(c, strlen(c), out, sizeof(out));
    CHECK_EQ(n, strlen(out));
    CHECK(!strcmp(out, "id=abc; Path=/; HttpOnly; Expires=Wed, 1 Jan 2031 00:00:00 GMT"));
    // A cookie named like an attribute keeps its name.
    n = httpx_cookie_clean("secure=1;secure", 15, out, sizeof(out));
    CHECK(!strcmp(out, "secure=1"));
    CHECK_EQ(httpx_cookie_clean(c, strlen(c), out, 10), 0);
    const char *p;
    n = httpx_cookie_pair(" a=b ; Path=/", 13, &p);
    CHECK_EQ(n, 3);
    CHECK(!strncmp(p, "a=b", 3));
}

static size_t dechunk(httpx_chunk *c, const char *in, char *out, size_t step)
{
    size_t n = strlen(in), o = 0;
    for (size_t i = 0; i < n; i += step) {
        uint8_t buf[64];
        size_t k = n - i < step ? n - i : step;
        memcpy(buf, in + i, k);
        size_t d = httpx_chunk_feed(c, buf, k);
        memcpy(out + o, buf, d);
        o += d;
    }
    out[o] = 0;
    return o;
}

static void test_chunks(void)
{
    const char *body = "5\r\nhello\r\n7;ext=1\r\n, world\r\n0\r\nTrailer: x\r\n\r\nextra";
    char out[64];
    for (size_t step = 1; step <= 20; step++) {
        httpx_chunk c;
        httpx_chunk_init(&c);
        CHECK_EQ(dechunk(&c, body, out, step), 12);
        CHECK(!strcmp(out, "hello, world"));
        CHECK(c.done);
        CHECK(!c.bad);
    }
    httpx_chunk c;
    httpx_chunk_init(&c);
    dechunk(&c, "A\nabcdefghij\n0\n\n", out, 3);
    CHECK(!strcmp(out, "abcdefghij"));
    CHECK(c.done);
    httpx_chunk_init(&c);
    dechunk(&c, "zz\r\n", out, 4);
    CHECK(c.bad);
    httpx_chunk_init(&c);
    dechunk(&c, "3\r\nabcX", out, 7);
    CHECK(c.bad);
}

static void test_forms(void)
{
    char out[64];
    CHECK(httpx_form_to_utf8("q=caf%E9+x&r=%93a%94", 20, out, sizeof(out)));
    CHECK(!strcmp(out, "q=caf%C3%A9+x&r=%E2%80%9Ca%E2%80%9D"));
    CHECK(httpx_form_to_utf8("a=%41%2B", 8, out, sizeof(out)));
    CHECK(!strcmp(out, "a=%41%2B"));
    CHECK(httpx_form_to_utf8("a=\xe9", 3, out, sizeof(out)));
    CHECK(!strcmp(out, "a=%C3%A9"));
    CHECK(!httpx_form_to_utf8("%E9%E9", 6, out, 8));
    char h[8];
    CHECK_EQ(httpx_header_safe("a\r\nb\x80xyz", 9, h, sizeof(h)), 7);
    CHECK(!strcmp(h, "a??b?xy"));
}

void test_httpx(void)
{
    test_heads();
    test_info();
    test_cookies();
    test_chunks();
    test_forms();
}
