// SPDX-License-Identifier: GPL-3.0-or-later
// The web proxy's URL resolving and rewriting.
#include <string.h>
#include "check.h"
#include "urlx.h"

static int resolves(const char *base, const char *ref, const char *want)
{
    char out[URLX_MAX];
    if (!urlx_resolve(base, ref, out, sizeof(out))) {
        return want == NULL;
    }
    if (!want || strcmp(out, want)) {
        fprintf(stderr, "resolve %s + %s = %s\n", base, ref, out);
        return 0;
    }
    return 1;
}

static void test_resolve(void)
{
    // RFC 3986 5.4 examples.
    const char *b = "http://a/b/c/d;p?q";
    CHECK(resolves(b, "g", "http://a/b/c/g"));
    CHECK(resolves(b, "./g", "http://a/b/c/g"));
    CHECK(resolves(b, "g/", "http://a/b/c/g/"));
    CHECK(resolves(b, "/g", "http://a/g"));
    CHECK(resolves(b, "//g", "http://g/"));
    CHECK(resolves(b, "?y", "http://a/b/c/d;p?y"));
    CHECK(resolves(b, "g?y", "http://a/b/c/g?y"));
    CHECK(resolves(b, "#s", "http://a/b/c/d;p?q#s"));
    CHECK(resolves(b, "g#s", "http://a/b/c/g#s"));
    CHECK(resolves(b, ";x", "http://a/b/c/;x"));
    CHECK(resolves(b, "", "http://a/b/c/d;p?q"));
    CHECK(resolves(b, ".", "http://a/b/c/"));
    CHECK(resolves(b, "./", "http://a/b/c/"));
    CHECK(resolves(b, "..", "http://a/b/"));
    CHECK(resolves(b, "../", "http://a/b/"));
    CHECK(resolves(b, "../g", "http://a/b/g"));
    CHECK(resolves(b, "../..", "http://a/"));
    CHECK(resolves(b, "../../g", "http://a/g"));
    CHECK(resolves(b, "../../../g", "http://a/g"));
    CHECK(resolves(b, "/./g", "http://a/g"));
    CHECK(resolves(b, "/../g", "http://a/g"));
    CHECK(resolves(b, "g.", "http://a/b/c/g."));
    CHECK(resolves(b, "..g", "http://a/b/c/..g"));
    CHECK(resolves(b, "./../g", "http://a/b/g"));
    CHECK(resolves(b, "g/./h", "http://a/b/c/g/h"));
    CHECK(resolves(b, "g/../h", "http://a/b/c/h"));
    CHECK(resolves(b, "http:g", "http://a/b/c/g"));
    // Absolute ones, case, ports, user info.
    CHECK(resolves(b, "HTTPS://Example.COM/X", "https://example.com/X"));
    CHECK(resolves(b, "https://u:p@h.com:8443/a/../b", "https://h.com:8443/b"));
    CHECK(resolves(b, "mailto:me@x.org", "mailto:me@x.org"));
    CHECK(resolves("https://h.com", "x", "https://h.com/x"));
    CHECK(resolves("https://h.com", "", "https://h.com/"));
    // Cleaning: spaces, tabs, backslashes, quotes, bytes over 0x7e.
    CHECK(resolves("http://h/", "  /a b\t\n/c\\d\"  ", "http://h/a%20b/c/d%22"));
    CHECK(resolves("http://h/", "/caf\xc3\xa9", "http://h/caf%C3%A9"));
    // Not absolute.
    CHECK(resolves("/rel", "x", NULL));
    // Too long.
    char lng[URLX_MAX + 10];
    memset(lng, 'a', sizeof(lng) - 1);
    lng[sizeof(lng) - 1] = 0;
    CHECK(resolves("http://h/", lng, NULL));
}

static void test_split_target(void)
{
    urlx_parts p;
    urlx_split("https://user@Host.com:8080/p/q?x=1#f", &p);
    CHECK_EQ(p.scheme_len, 5);
    CHECK(p.authority);
    CHECK_EQ(p.host_len, 8);
    CHECK_EQ(p.port, 8080);
    CHECK_EQ(p.path_len, 4);
    CHECK_EQ(p.query_len, 4);
    CHECK_EQ(p.frag_len, 2);
    urlx_split("http://[::1]:99/", &p);
    CHECK_EQ(p.host_len, 5);
    CHECK_EQ(p.port, 99);
    urlx_split("http://h:99999/", &p);
    CHECK_EQ(p.port, -1);

    bool https, given;
    char host[URLX_HOST_MAX + 1];
    uint16_t port;
    const char *t;
    size_t tl;
    CHECK(urlx_target("https://Ex.com/a?b#c", &https, host, &port, &given, &t, &tl));
    CHECK(https);
    CHECK(!given);
    CHECK_EQ(port, 443);
    CHECK(!strcmp(host, "ex.com"));
    CHECK_EQ(tl, 4);
    CHECK(!strncmp(t, "/a?b", tl));
    CHECK(urlx_target("http://ex.com:8080", &https, host, &port, &given, &t, &tl));
    CHECK(!https);
    CHECK(given);
    CHECK_EQ(port, 8080);
    CHECK_EQ(tl, 1);
    CHECK_EQ(t[0], '/');
    CHECK(!urlx_target("ftp://ex.com/", &https, host, &port, &given, &t, &tl));
    CHECK(!urlx_target("http:///x", &https, host, &port, &given, &t, &tl));
}

static void test_rewrite(void)
{
    char out[URLX_MAX * 3];
    CHECK(urlx_rewrite("https://h.com/a?b=1&c=2#top", URLX_PROXY, out, sizeof(out)));
    CHECK(!strcmp(out, "http://h.com/a?b=1&c=2#top"));
    CHECK(urlx_rewrite("https://h.com:443", URLX_PROXY, out, sizeof(out)));
    CHECK(!strcmp(out, "http://h.com/"));
    CHECK(urlx_rewrite("https://h.com:8443/x", URLX_PROXY, out, sizeof(out)));
    CHECK(!strcmp(out, "http://h.com.https:8443/x"));
    CHECK(urlx_rewrite("http://h.com:8080/x", URLX_PROXY, out, sizeof(out)));
    CHECK(!strcmp(out, "http://h.com:8080/x"));

    // The mark back to https, as the proxy gets it from the browser.
    char back[URLX_MAX];
    CHECK(urlx_unmark("http://h.com.https:8443/x?a=1", back, sizeof(back)));
    CHECK(!strcmp(back, "https://h.com:8443/x?a=1"));
    CHECK(urlx_unmark("http://H.COM.HTTPS:8443", back, sizeof(back)));
    CHECK(!strcmp(back, "https://H.COM:8443/"));
    CHECK(urlx_rewrite("https://h.com:8443", URLX_PROXY, out, sizeof(out)));
    CHECK(urlx_unmark(out, back, sizeof(back)));
    CHECK(!strcmp(back, "https://h.com:8443/"));
    strcpy(back, "x");
    CHECK(!urlx_unmark("http://h.com:8443/x", back, sizeof(back)));
    CHECK(!urlx_unmark("http://h.com.https/x", back, sizeof(back)));
    CHECK(!urlx_unmark("http://.https:81/x", back, sizeof(back)));
    CHECK(!urlx_unmark("https://h.com.https:8443/x", back, sizeof(back)));
    CHECK(!strcmp(back, "x"));
    CHECK(!urlx_unmark("http://h.com.https:8443/abcdef", back, 20));
    CHECK(urlx_rewrite("https://h.com/a?b=1&c=2 3+4#top", URLX_GO, out, sizeof(out)));
    CHECK(!strcmp(out, "/go?u=https://h.com/a?b=1%26c=2%203%2B4#top"));
    CHECK(urlx_rewrite("mailto:a@b.c", URLX_GO, out, sizeof(out)));
    CHECK(!strcmp(out, "mailto:a@b.c"));
    CHECK(!urlx_rewrite("javascript:void(0)", URLX_GO, out, sizeof(out)));
    CHECK(!urlx_rewrite("JavaScript:x()", URLX_PROXY, out, sizeof(out)));
    CHECK(!urlx_rewrite("data:image/png;base64,xx", URLX_PROXY, out, sizeof(out)));
    CHECK(!urlx_rewrite("http://h.com/abcdef", URLX_GO, out, 12));

    CHECK(urlx_qenc("a&b#c%d\"", 8, out, sizeof(out)));
    CHECK(!strcmp(out, "a%26b%23c%25d%22"));
    CHECK(urlx_same_host("http://A.com/x", "https://a.com:8/y"));
    CHECK(!urlx_same_host("http://a.com/x", "http://www.a.com/"));

    CHECK(urlx_from_user("  example.com/x ", out, sizeof(out)));
    CHECK(!strcmp(out, "http://example.com/x"));
    CHECK(urlx_from_user("HTTPS://Example.com", out, sizeof(out)));
    CHECK(!strcmp(out, "https://example.com/"));
    CHECK(urlx_from_user("localhost:8080", out, sizeof(out)));
    CHECK(!strcmp(out, "http://localhost:8080/"));
    CHECK(!urlx_from_user("   ", out, sizeof(out)));
}

void test_urlx(void)
{
    test_resolve();
    test_split_target();
    test_rewrite();
}
