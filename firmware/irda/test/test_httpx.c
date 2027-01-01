// SPDX-License-Identifier: GPL-3.0-or-later
// The web proxy's HTTP pieces: heads, headers, chunks, cookies, forms.
#include <stdio.h>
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

// X-Pollen: raw, a request passed through untouched.
static void test_raw(void)
{
    char ae[64];
    const char *a = "GET http://example.com/ HTTP/1.0\r\nHost: example.com\r\nX-Pollen: raw\r\n"
                    "Accept-Encoding: gzip, deflate\r\n\r\n";
    CHECK(httpx_request_raw(a, strlen(a), ae, sizeof(ae)));
    CHECK(!strcmp(ae, "gzip, deflate"));
    const char *b = "GET http://example.com/ HTTP/1.0\r\nx-pollen:  RAW \r\n\r\n";
    CHECK(httpx_request_raw(b, strlen(b), ae, sizeof(ae)));
    CHECK(!strcmp(ae, "identity"));
    const char *c = "GET http://example.com/ HTTP/1.0\r\nX-POLLEN: Raw\r\nAccept-Encoding: gzip\r\n\r\n";
    CHECK(httpx_request_raw(c, strlen(c), ae, sizeof(ae)));
    CHECK(!strcmp(ae, "gzip"));
    const char *d = "GET http://example.com/ HTTP/1.0\r\nAccept-Encoding: gzip\r\n\r\n";
    CHECK(!httpx_request_raw(d, strlen(d), ae, sizeof(ae)));
    const char *e = "GET http://example.com/ HTTP/1.0\r\nX-Pollen: rawer\r\n\r\n";
    CHECK(!httpx_request_raw(e, strlen(e), ae, sizeof(ae)));

    // Several lines are joined, and only whole codings are kept.
    const char *j = "GET / HTTP/1.0\r\nAccept-Encoding: gzip\r\nX-Pollen: raw\r\nAccept-Encoding:\r\n"
                    "Accept-Encoding:  deflate ,, br \r\n\r\n";
    CHECK(httpx_request_raw(j, strlen(j), ae, sizeof(ae)));
    CHECK(!strcmp(ae, "gzip, deflate, br"));
    const char *k = "GET / HTTP/1.0\r\nAccept-Encoding: gzip, deflate;q=0.5, br\r\nAccept-Encoding: x\r\n\r\n";
    char cut[20];
    httpx_request_raw(k, strlen(k), cut, sizeof(cut));
    CHECK(!strcmp(cut, "gzip, deflate;q=0.5"));
    httpx_request_raw(k, strlen(k), cut, 19);
    CHECK(!strcmp(cut, "gzip"));
    const char *l = "GET / HTTP/1.0\r\nAccept-Encoding: a-coding-too-long-to-fit, br\r\n\r\n";
    httpx_request_raw(l, strlen(l), cut, sizeof(cut));
    CHECK(!strcmp(cut, "identity"));

    // Redirects: a raw request's all go back to the browser.
    CHECK(!httpx_redirect_out("http://a/x", true, false, true));
    CHECK(httpx_redirect_out("https://a/x", true, true, true));
    CHECK(httpx_redirect_out("http://b/", true, false, false));
    CHECK(!httpx_redirect_out("https://b/", false, false, false));
    CHECK(httpx_redirect_out("ftp://a/", false, false, true));

    // To the site: the browser's Accept-Encoding, no X-Pollen.
    char out[512];
    const char *accept = "text/html,application/xhtml+xml,*/*;q=0.8";
    int n = httpx_request_start(out, sizeof(out), false, "/wiki/A?x=1", 11, "en.wikipedia.org", false, 80, "UA/1",
                                accept, "gzip, deflate", 0);
    CHECK_EQ(n, (int)strlen(out));
    CHECK(strstr(out, "\r\nAccept-Encoding: gzip, deflate\r\n") != NULL);
    CHECK(strstr(out, "Pollen") == NULL);
    // Without it, the same head as before.
    n = httpx_request_start(out, sizeof(out), false, "/wiki/A?x=1", 11, "en.wikipedia.org", false, 80, "UA/1",
                            accept, "identity", 0);
    CHECK(!strcmp(out, "GET /wiki/A?x=1 HTTP/1.1\r\nHost: en.wikipedia.org\r\nUser-Agent: UA/1\r\n"
                       "Accept: text/html,application/xhtml+xml,*/*;q=0.8\r\nAccept-Language: en-CA,en;q=0.8\r\n"
                       "Accept-Encoding: identity\r\nConnection: close\r\n"));
    n = httpx_request_start(out, sizeof(out), true, "f", 1, "h", true, 8443, "UA/1", "*/*", "gzip", 7);
    CHECK(!strcmp(out, "POST /f HTTP/1.1\r\nHost: h:8443\r\nUser-Agent: UA/1\r\nAccept: */*\r\n"
                       "Accept-Language: en-CA,en;q=0.8\r\nAccept-Encoding: gzip\r\nConnection: close\r\n"
                       "Content-Type: application/x-www-form-urlencoded\r\nContent-Length: 7\r\n"));
    CHECK_EQ(httpx_request_start(out, 40, false, "/", 1, "example.com", false, 80, "UA/1", "*/*", "gzip", 0), -1);

    // A gzip body sent chunked comes out byte for byte, NULs and all.
    static const uint8_t gz[] = {0x1f, 0x8b, 0x08, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x03, 0x0d, 0x0a,
                                 0x30, 0x0d, 0x0a, 0xcb, 0x48, 0xcd, 0xc9, 0xc9, 0x07, 0x00, 0x86, 0xa6,
                                 0x10, 0x36, 0x05, 0x00, 0x00, 0x00};
    uint8_t wire[128];
    size_t wl = 0;
    wl += (size_t)snprintf((char *)wire, sizeof(wire), "a\r\n");
    memcpy(wire + wl, gz, 10);
    wl += 10;
    wl += (size_t)snprintf((char *)wire + wl, sizeof(wire) - wl, "\r\n%x\r\n", (unsigned)(sizeof(gz) - 10));
    memcpy(wire + wl, gz + 10, sizeof(gz) - 10);
    wl += sizeof(gz) - 10;
    wl += (size_t)snprintf((char *)wire + wl, sizeof(wire) - wl, "\r\n0\r\n\r\n");
    for (size_t step = 1; step <= wl; step++) {
        httpx_chunk ch;
        httpx_chunk_init(&ch);
        uint8_t got[64], buf[128];
        size_t gl = 0;
        for (size_t i = 0; i < wl; i += step) {
            size_t k = wl - i < step ? wl - i : step;
            memcpy(buf, wire + i, k);
            size_t d = httpx_chunk_feed(&ch, buf, k);
            memcpy(got + gl, buf, d);
            gl += d;
        }
        CHECK_EQ(gl, sizeof(gz));
        CHECK(!memcmp(got, gz, sizeof(gz)));
        CHECK(ch.done);
        CHECK(!ch.bad);
    }
}

void test_httpx(void)
{
    test_raw();
    test_heads();
    test_info();
    test_cookies();
    test_chunks();
    test_forms();
}
