// SPDX-License-Identifier: GPL-3.0-or-later
// The streaming JSON reader: values, paths, escapes, chunk splits and bad
// input.
#include <stdlib.h>
#include <string.h>
#include "check.h"
#include "jsonx.h"

// Events as text, "path=kind:value" lines, string pieces joined.
typedef struct {
    char log[16384];
    size_t len;
    char str[8192];
    size_t str_len;
    int parts;
    bool part_split_char;   // a piece started inside a UTF-8 character
    size_t biggest_part;
    int stop_after;         // stop at this event, 0 for never
    int events;
} rec;

static void path_text(const jx *j, char *out, size_t size)
{
    size_t o = 0;
    out[0] = 0;
    for (int i = 0; i < j->depth && o + 48 < size; i++) {
        if (i) {
            out[o++] = '.';
        }
        if (j->lv[i].arr) {
            o += (size_t)snprintf(out + o, size - o, "%u", (unsigned)j->lv[i].index);
        } else {
            o += (size_t)snprintf(out + o, size - o, "%s", j->lv[i].key);
        }
    }
}

static void cb(void *user, jx *j, jx_event ev, const char *v, size_t n)
{
    rec *r = user;
    static const char *names[] = {"s", "part", "n", "t", "f", "null", "{", "}", "[", "]"};
    r->events++;
    if (ev == JX_STR_PART || ev == JX_STR) {
        if (n && ((unsigned char)v[0] & 0xc0) == 0x80) {
            r->part_split_char = true;
        }
        if (n > r->biggest_part) {
            r->biggest_part = n;
        }
        if (r->str_len + n < sizeof(r->str)) {
            memcpy(r->str + r->str_len, v, n);
            r->str_len += n;
        }
        r->parts++;
        if (ev == JX_STR_PART) {
            return;
        }
        v = r->str;
        n = r->str_len;
    }
    char path[256];
    path_text(j, path, sizeof(path));
    int k = snprintf(r->log + r->len, sizeof(r->log) - r->len, "%s=%s:%.*s\n", path, names[ev], (int)n, v);
    if (k > 0 && r->len + (size_t)k < sizeof(r->log)) {
        r->len += (size_t)k;
    }
    if (ev == JX_STR) {
        r->str_len = 0;
    }
    if (r->stop_after && r->events == r->stop_after) {
        j->stop = true;
    }
}

// Parses text in chunks of chunk bytes (0 for all at once); the result of
// jx_finish, with the events in r.
static bool parse(const char *text, size_t len, size_t chunk, rec *r)
{
    static jx j;
    memset(r, 0, sizeof(*r));
    jx_init(&j, cb, r);
    if (!chunk) {
        chunk = len ? len : 1;
    }
    for (size_t i = 0; i < len; i += chunk) {
        size_t n = len - i < chunk ? len - i : chunk;
        if (!jx_feed(&j, (const uint8_t *)text + i, n)) {
            return false;
        }
    }
    return jx_finish(&j);
}

// Same events whatever the chunk size; false if it fails at any.
static bool parse_all(const char *text, const char *want)
{
    static rec r, r2;
    size_t len = strlen(text);
    bool ok = parse(text, len, 0, &r);
    if (want && (!ok || strcmp(r.log, want))) {
        fprintf(stderr, "json %s:\n got %s want %s\n", text, r.log, want);
        return false;
    }
    static const size_t chunks[] = {1, 2, 3, 5, 7};
    for (size_t c = 0; c < sizeof(chunks) / sizeof(chunks[0]); c++) {
        bool ok2 = parse(text, len, chunks[c], &r2);
        if (ok2 != ok || (ok && strcmp(r.log, r2.log))) {
            fprintf(stderr, "json %s in chunks of %zu: %s\n", text, chunks[c], r2.log);
            return false;
        }
    }
    return ok;
}

static bool bad(const char *text)
{
    static rec r;
    size_t len = strlen(text);
    if (parse(text, len, 0, &r)) {
        fprintf(stderr, "json %s: taken as good\n", text);
        return false;
    }
    if (parse(text, len, 1, &r)) {
        fprintf(stderr, "json %s: taken as good byte by byte\n", text);
        return false;
    }
    return true;
}

static void test_values(void)
{
    CHECK(parse_all("{\"a\":1,\"b\":[true,false,null],\"c\":{\"d\":\"x\"}}",
                    "={:\na=n:1\nb=[:\nb.0=t:true\nb.1=f:false\nb.2=null:null\nb=]:\nc={:\nc.d=s:x\nc=}:\n=}:\n"));
    CHECK(parse_all(" \n\t{ \"a\" : [ ] , \"b\" : { } }\r\n ", "={:\na=[:\na=]:\nb={:\nb=}:\n=}:\n"));
    CHECK(parse_all("[[1,[2]],{\"k\":[\"v\"]}]",
                    "=[:\n0=[:\n0.0=n:1\n0.1=[:\n0.1.0=n:2\n0.1=]:\n0=]:\n1={:\n1.k=[:\n1.k.0=s:v\n1.k=]:\n1=}:\n=]:\n"));
    CHECK(parse_all("\"top\"", "=s:top\n"));
    CHECK(parse_all("12", "=n:12\n"));
    CHECK(parse_all("-0", "=n:-0\n"));
    CHECK(parse_all("[0,-1.5e+10,0.25,3E-2,1e9]", "=[:\n0=n:0\n1=n:-1.5e+10\n2=n:0.25\n3=n:3E-2\n4=n:1e9\n=]:\n"));
    CHECK(parse_all("true", "=t:true\n"));
    CHECK(parse_all("{\"\":\"empty key\"}", "={:\n=s:empty key\n=}:\n"));
    // Keys past JX_KEY_MAX are cut.
    CHECK(parse_all("{\"abcdefghijklmnopqrstuvwxyzabcdefghijklmnopqrstuvwxyz\":0}",
                    "={:\nabcdefghijklmnopqrstuvwxyzabcdefghijklmn=n:0\n=}:\n"));
}

static void test_escapes(void)
{
    CHECK(parse_all("\"a\\\"b\\\\c\\/d\\n\\t\\r\\b\\f\"", "=s:a\"b\\c/d\n\t\r\b\f\n"));
    CHECK(parse_all("\"\\u00e9\\u20AC\\u0041\"", "=s:\xc3\xa9\xe2\x82\xac" "A\n"));
    // Raw UTF-8 passes as it is.
    CHECK(parse_all("\"caf\xc3\xa9 \xe2\x82\xac\"", "=s:caf\xc3\xa9 \xe2\x82\xac\n"));
    // Surrogate pairs.
    CHECK(parse_all("\"\\ud83d\\ude00!\"", "=s:\xf0\x9f\x98\x80!\n"));
    CHECK(parse_all("\"\\uD834\\uDD1E\"", "=s:\xf0\x9d\x84\x9e\n"));
    // Halves on their own become U+FFFD.
    CHECK(parse_all("\"\\ud83dx\"", "=s:\xef\xbf\xbdx\n"));
    CHECK(parse_all("\"\\ude00\"", "=s:\xef\xbf\xbd\n"));
    CHECK(parse_all("\"\\ud83d\"", "=s:\xef\xbf\xbd\n"));
    CHECK(parse_all("\"\\ud83d\\u0041\"", "=s:\xef\xbf\xbd" "A\n"));
    CHECK(parse_all("\"\\ud83d\\n\"", "=s:\xef\xbf\xbd\n\n"));
    CHECK(parse_all("\"\\ud83d\\ud83d\\ude00\"", "=s:\xef\xbf\xbd\xf0\x9f\x98\x80\n"));
    CHECK(parse_all("\"a\\u0000b\"", "=s:a\xef\xbf\xbd" "b\n"));
    // Escapes in keys.
    CHECK(parse_all("{\"k\\u0065y\":1}", "={:\nkey=n:1\n=}:\n"));
}

static void test_bad(void)
{
    CHECK(bad(""));
    CHECK(bad("   "));
    CHECK(bad("{\"a\" 1}"));
    CHECK(bad("{\"a\":1,}"));
    CHECK(bad("[1,]"));
    CHECK(bad("{,}"));
    CHECK(bad("[1 2]"));
    CHECK(bad("{\"a\":1}}"));
    CHECK(bad("]"));
    CHECK(bad("[1"));
    CHECK(bad("{\"a\""));
    CHECK(bad("\"open"));
    CHECK(bad("tru"));
    CHECK(bad("trux"));
    CHECK(bad("nul l"));
    CHECK(bad("01"));
    CHECK(bad("1."));
    CHECK(bad("-"));
    CHECK(bad("1e"));
    CHECK(bad("+1"));
    CHECK(bad("1.2.3"));
    CHECK(bad("[1}"));
    CHECK(bad("{\"a\":1]"));
    CHECK(bad("{1:2}"));
    CHECK(bad("\"a\nb\""));
    CHECK(bad("\"\\x\""));
    CHECK(bad("\"\\u12g4\""));
    CHECK(bad("\"a\" \"b\""));
    CHECK(bad("'a'"));
    // Too deep.
    char deep[64];
    memset(deep, '[', JX_DEPTH + 1);
    deep[JX_DEPTH + 1] = 0;
    CHECK(bad(deep));
    memset(deep, 0, sizeof(deep));
    for (int i = 0; i < JX_DEPTH; i++) {
        deep[i] = '[';
        deep[JX_DEPTH + i] = ']';
    }
    static rec r;
    CHECK(parse(deep, strlen(deep), 0, &r));
}

static void test_long_string(void)
{
    // 1500 'e' with an acute accent between ASCII, so pieces must break
    // between characters.
    static char text[8192], want[8192];
    size_t t = 0, w = 0;
    text[t++] = '"';
    for (int i = 0; i < 1500; i++) {
        if (i % 3 == 2) {
            text[t++] = 'x';
            want[w++] = 'x';
        } else if (i % 7 == 0) {
            memcpy(text + t, "\\u00e9", 6);
            t += 6;
            memcpy(want + w, "\xc3\xa9", 2);
            w += 2;
        } else {
            memcpy(text + t, "\xe2\x82\xac", 3);
            t += 3;
            memcpy(want + w, "\xe2\x82\xac", 3);
            w += 3;
        }
    }
    text[t++] = '"';
    text[t] = 0;
    static rec r;
    static const size_t chunks[] = {0, 1, 3, 100, 511, 513};
    for (size_t c = 0; c < sizeof(chunks) / sizeof(chunks[0]); c++) {
        CHECK(parse(text, t, chunks[c], &r));
        CHECK(r.parts > 1);
        CHECK(!r.part_split_char);
        CHECK(r.biggest_part <= JX_VAL_MAX);
        CHECK(r.len == w + 4 && !memcmp(r.log, "=s:", 3) && !memcmp(r.log + 3, want, w));
    }
}

static jx_event last_ev;
static bool matched[4];

static void match_cb(void *user, jx *j, jx_event ev, const char *v, size_t n)
{
    (void)user;
    (void)v;
    (void)n;
    last_ev = ev;
    if (ev == JX_STR && jx_match(j, "query.pages.0.title")) {
        matched[0] = true;
    }
    if (ev == JX_STR && jx_match(j, "query.pages.*.title") && j->lv[2].index == 1) {
        matched[1] = true;
    }
    if (ev == JX_OBJ && jx_match(j, "")) {
        matched[2] = true;
    }
    if (ev == JX_ARR_END && jx_match(j, "query.pages")) {
        matched[3] = true;
    }
    // Patterns that mustn't match.
    if (jx_match(j, "query.pages.0") && ev == JX_STR) {
        matched[0] = false;
    }
    if (jx_match(j, "query.*.*.title.x") || jx_match(j, "query.pages.a.title") || jx_match(j, "query.pages.00x.title")) {
        matched[1] = false;
    }
}

static void test_match(void)
{
    static const char text[] = "{\"query\":{\"pages\":[{\"title\":\"A\"},{\"title\":\"B\"}]}}";
    jx j;
    memset(matched, 0, sizeof(matched));
    jx_init(&j, match_cb, NULL);
    CHECK(jx_feed(&j, (const uint8_t *)text, strlen(text)));
    CHECK(jx_finish(&j));
    CHECK(matched[0] && matched[1] && matched[2] && matched[3]);
    CHECK(last_ev == JX_OBJ_END);
}

static void test_stop(void)
{
    static rec r;
    static const char text[] = "[1,2,3]";
    jx j;
    memset(&r, 0, sizeof(r));
    r.stop_after = 2;
    jx_init(&j, cb, &r);
    CHECK(!jx_feed(&j, (const uint8_t *)text, strlen(text)));
    CHECK(!j.err);
    CHECK(!jx_finish(&j));
    CHECK(!strcmp(r.log, "=[:\n0=n:1\n"));
}

void test_jsonx(void)
{
    test_values();
    test_escapes();
    test_bad();
    test_long_string();
    test_match();
    test_stop();
}
