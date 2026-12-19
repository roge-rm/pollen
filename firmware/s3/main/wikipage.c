// SPDX-License-Identifier: GPL-3.0-or-later
// See wikipage.h.
#include "wikipage.h"
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include "charset.h"

const wp_lang wp_langs[] = {
    {"en", "English"},   {"de", "Deutsch"},  {"fr", "Fran\xe7" "ais"}, {"es", "Espa\xf1ol"},
    {"it", "Italiano"},  {"nl", "Nederlands"}, {"pt", "Portugu\xeas"}, {"sv", "Svenska"},
    {"da", "Dansk"},     {"no", "Norsk"},    {"fi", "Suomi"},       {"ca", "Catal\xe0"},
};
const int wp_nlangs = (int)(sizeof(wp_langs) / sizeof(wp_langs[0]));

bool wp_lang_valid(const char *code, size_t len)
{
    if (len < 2 || len > 12 || (len == 3 && !memcmp(code, "www", 3)) || code[0] == '-' || code[len - 1] == '-') {
        return false;
    }
    for (size_t i = 0; i < len; i++) {
        if (!((code[i] >= 'a' && code[i] <= 'z') || code[i] == '-')) {
            return false;
        }
    }
    return true;
}

bool wp_lang_listed(const char *code)
{
    for (int i = 0; i < wp_nlangs; i++) {
        if (!strcmp(code, wp_langs[i].code)) {
            return true;
        }
    }
    return false;
}

// --- Text ---

static int hexv(char c)
{
    if (c >= '0' && c <= '9') {
        return c - '0';
    }
    if (c >= 'a' && c <= 'f') {
        return c - 'a' + 10;
    }
    if (c >= 'A' && c <= 'F') {
        return c - 'A' + 10;
    }
    return -1;
}

static bool utf8_valid(const uint8_t *s, size_t n)
{
    for (size_t i = 0; i < n;) {
        uint8_t c = s[i];
        size_t k;
        if (c < 0x80) {
            k = 0;
        } else if (c >= 0xc2 && c <= 0xdf) {
            k = 1;
        } else if ((c & 0xf0) == 0xe0) {
            k = 2;
        } else if (c >= 0xf0 && c <= 0xf4) {
            k = 3;
        } else {
            return false;
        }
        if (n - i <= k) {
            return false;
        }
        for (size_t m = 1; m <= k; m++) {
            if ((s[i + m] & 0xc0) != 0x80) {
                return false;
            }
        }
        i += k + 1;
    }
    return true;
}

// Percent-decodes in (and '+' as a space when plus), then makes it UTF-8:
// kept as it is if it is UTF-8 already, else taken as Windows-1252. Spaces
// trimmed from the ends. False if it doesn't fit.
static bool decode_text(const char *in, size_t len, bool plus, char *out, size_t size)
{
    uint8_t raw[WP_TITLE_MAX * 2];
    size_t n = 0;
    for (size_t i = 0; i < len; i++) {
        uint8_t c = (uint8_t)in[i];
        if (c == '%' && i + 2 < len && hexv(in[i + 1]) >= 0 && hexv(in[i + 2]) >= 0) {
            c = (uint8_t)(hexv(in[i + 1]) * 16 + hexv(in[i + 2]));
            i += 2;
        } else if (c == '+' && plus) {
            c = ' ';
        }
        if (!c || n >= sizeof(raw)) {
            return false;
        }
        if (c < 0x20) {
            c = ' ';
        }
        raw[n++] = c;
    }
    size_t a = 0, b = n;
    while (a < b && raw[a] == ' ') {
        a++;
    }
    while (b > a && raw[b - 1] == ' ') {
        b--;
    }
    size_t o = 0;
    if (utf8_valid(raw + a, b - a)) {
        if (b - a >= size) {
            return false;
        }
        memcpy(out, raw + a, b - a);
        o = b - a;
    } else {
        for (size_t i = a; i < b; i++) {
            char u[4];
            size_t k = cs_utf8(cs_1252_to_cp(raw[i]), u);
            if (o + k >= size) {
                return false;
            }
            memcpy(out + o, u, k);
            o += k;
        }
    }
    out[o] = 0;
    return true;
}

// Bytes of s that fit in room, not cutting a UTF-8 character.
static size_t utf8_fit(const char *s, size_t n, size_t room)
{
    if (n <= room) {
        return n;
    }
    while (room && ((uint8_t)s[room] & 0xc0) == 0x80) {
        room--;
    }
    return room;
}

// Appends a string piece to a field, cut to fit at a whole character.
static void app(char *dst, size_t *len, size_t cap, const char *v, size_t n)
{
    size_t k = utf8_fit(v, n, cap - 1 - *len);
    memcpy(dst + *len, v, k);
    *len += k;
    dst[*len] = 0;
}

static void app_str(char *dst, size_t cap, const char *v, size_t n)
{
    size_t len = strlen(dst);
    app(dst, &len, cap, v, n);
}

// UTF-8 to Windows-1252, not escaped.
static void to_1252(const char *s, size_t n, char *out, size_t size)
{
    cs_dec d;
    cs_dec_init(&d, CS_UTF8);
    size_t o = 0;
    for (size_t i = 0; i < n; i++) {
        uint32_t cp[4];
        int k = cs_dec_byte(&d, (uint8_t)s[i], cp);
        for (int m = 0; m < k; m++) {
            char c[3];
            size_t cl = cs_to_1252(cp[m], c);
            if (o + cl >= size) {
                out[o] = 0;
                return;
            }
            memcpy(out + o, c, cl);
            o += cl;
        }
    }
    out[o] = 0;
}

bool wp_same_title(const char *a, const char *b)
{
    for (;; a++, b++) {
        char x = *a == '_' ? ' ' : *a, y = *b == '_' ? ' ' : *b;
        if (x != y) {
            return false;
        }
        if (!x) {
            return true;
        }
    }
}

bool wp_article_url(const char *lang, const char *title, size_t tlen, char *out, size_t size)
{
    static const char hex[] = "0123456789ABCDEF";
    int n = snprintf(out, size, "https://%s.wikipedia.org/wiki/", lang);
    if (n < 0 || (size_t)n >= size) {
        return false;
    }
    size_t o = (size_t)n;
    for (size_t i = 0; i < tlen; i++) {
        uint8_t c = (uint8_t)title[i];
        if (o + 4 >= size) {
            return false;
        }
        if (c == ' ') {
            out[o++] = '_';
        } else if (c <= 0x20 || c >= 0x7f || strchr("\"#%&+<>?[]\\^`{|}", c)) {
            out[o++] = '%';
            out[o++] = hex[c >> 4];
            out[o++] = hex[c & 15];
        } else {
            out[o++] = (char)c;
        }
    }
    out[o] = 0;
    return true;
}

// --- Addresses ---

// The raw value of key in a query ("a=1&b=2"), or NULL.
static const char *qparam(const char *q, size_t qlen, const char *key, size_t *len)
{
    size_t kl = strlen(key);
    size_t i = 0;
    while (i < qlen) {
        size_t n = 0;
        while (i + n < qlen && q[i + n] != '&') {
            n++;
        }
        if (n >= kl && !memcmp(q + i, key, kl) && (n == kl || q[i + kl] == '=')) {
            *len = n > kl ? n - kl - 1 : 0;
            return n > kl ? q + i + kl + 1 : q + i + n;
        }
        i += n + 1;
    }
    return NULL;
}

static bool qtext(const char *q, size_t qlen, const char *key, char *out, size_t size)
{
    size_t vl;
    const char *v = qparam(q, qlen, key, &vl);
    out[0] = 0;
    return v && decode_text(v, vl, true, out, size);
}

static bool path_is(const char *p, size_t n, const char *want)
{
    return strlen(want) == n && !memcmp(p, want, n);
}

void wp_route_url(const char *url, wp_route *r)
{
    memset(r, 0, sizeof(*r));
    r->kind = WR_NONE;
    urlx_parts u;
    urlx_split(url, &u);
    bool web = (u.scheme_len == 4 && !strncasecmp(url, "http", 4)) || (u.scheme_len == 5 && !strncasecmp(url, "https", 5));
    if (!web || !u.authority || !u.host_len || u.host_len > URLX_HOST_MAX || (u.port >= 0 && u.port != 80 && u.port != 443)) {
        return;
    }
    char host[URLX_HOST_MAX + 1];
    for (size_t i = 0; i < u.host_len; i++) {
        char c = url[u.host_off + i];
        host[i] = c >= 'A' && c <= 'Z' ? (char)(c - 'A' + 'a') : c;
    }
    host[u.host_len] = 0;
    if (u.host_len && host[u.host_len - 1] == '.') {
        host[--u.host_len] = 0;
    }
    const char *path = url + u.path_off;
    size_t pl = u.path_len;
    const char *q = u.query_len ? url + u.query_off + 1 : "";
    size_t ql = u.query_len ? u.query_len - 1 : 0;

    if (!strcmp(host, "www.wikipedia.org") || !strcmp(host, "wikipedia.org")) {
        if (pl <= 1 || path_is(path, pl, "/index.html")) {
            r->kind = WR_PORTAL;
            char l[WP_LANG_MAX + 1];
            if (qtext(q, ql, "lang", l, sizeof(l)) && wp_lang_valid(l, strlen(l))) {
                strcpy(r->set_lang, l);
            }
        } else if (path_is(path, pl, "/history")) {
            r->kind = WR_HISTORY;
            size_t vl;
            r->clear = qparam(q, ql, "clear", &vl) != NULL;
        } else if (path_is(path, pl, "/search-redirect.php")) {
            r->kind = WR_SEARCH;
            char l[WP_LANG_MAX + 1];
            if (qtext(q, ql, "language", l, sizeof(l)) && wp_lang_valid(l, strlen(l))) {
                strcpy(r->lang, l);
            }
            qtext(q, ql, "search", r->text, sizeof(r->text));
        }
        return;
    }
    static const char suffix[] = ".wikipedia.org";
    size_t sl = sizeof(suffix) - 1;
    if (u.host_len <= sl || strcmp(host + u.host_len - sl, suffix)) {
        return;
    }
    size_t ll = u.host_len - sl;
    if (ll > 2 && !memcmp(host + ll - 2, ".m", 2)) {
        ll -= 2;
    }
    if (!wp_lang_valid(host, ll)) {
        return;
    }
    memcpy(r->lang, host, ll);
    r->lang[ll] = 0;

    if (pl <= 1 || path_is(path, pl, "/wiki") || path_is(path, pl, "/wiki/")) {
        r->kind = WR_FEED;
        return;
    }
    size_t vl;
    if (path_is(path, pl, "/w/index.php")) {
        char t[64];
        if (qparam(q, ql, "search", &vl)) {
            r->kind = WR_SEARCH;
            r->fulltext = qparam(q, ql, "fulltext", &vl) != NULL;
            qtext(q, ql, "search", r->text, sizeof(r->text));
        } else if (qtext(q, ql, "title", t, sizeof(t)) && !strcasecmp(t, "Special:Random")) {
            r->kind = WR_RANDOM;
        }
        return;
    }
    if (pl <= 6 || memcmp(path, "/wiki/", 6)) {
        return;
    }
    char title[WP_TITLE_MAX];
    if (!decode_text(path + 6, pl - 6, false, title, sizeof(title))) {
        return;
    }
    for (char *p = title; *p; p++) {
        if (*p == '_') {
            *p = ' ';
        }
    }
    if (!strcasecmp(title, "Special:Search")) {
        r->kind = WR_SEARCH;
        r->fulltext = qparam(q, ql, "fulltext", &vl) != NULL;
        qtext(q, ql, "search", r->text, sizeof(r->text));
    } else if (!strcasecmp(title, "Special:Random")) {
        r->kind = WR_RANDOM;
    } else if (!strncasecmp(title, "Special:", 8) || !*title || !wp_title_is_article(title, NULL)) {
        return;
    } else {
        if (ql) {
            const char *v;
            bool full = false;
            if (!((v = qparam(q, ql, "pollen_section", &vl)) && vl && vl <= 4 && vl + 15 == ql)) {
                v = qparam(q, ql, "pollen_full", &vl);
                full = v && vl && vl <= 4 && vl + 12 == ql;
                if (!full) {
                    v = NULL;
                }
            }
            if (v) {
                int n = 0;
                for (size_t i = 0; i < vl; i++) {
                    if (v[i] < '0' || v[i] > '9') {
                        return;
                    }
                    n = n * 10 + (v[i] - '0');
                }
                r->section = n;
                r->full = full;
            } else if (qparam(q, ql, "pollen_langs", &vl) && ql <= 14) {
                r->langs = true;
            } else if ((v = qparam(q, ql, "pollen_save", &vl)) && vl == 3 && ql == 15 &&
                       (!memcmp(v, "pdb", 3) || !memcmp(v, "txt", 3))) {
                r->save = v[0] == 'p' ? 'p' : 't';
            } else {
                return;
            }
        }
        r->kind = WR_ARTICLE;
        strcpy(r->text, title);
    }
}

// --- Page output ---

void wp_buf_init(wp_buf *b, char *buf, size_t size)
{
    b->buf = buf;
    b->size = size;
    b->len = 0;
    b->full = size <= WP_RESERVE;
    b->title[0] = 0;
    if (size) {
        buf[0] = 0;
    }
}

static void put(wp_buf *b, const char *s, size_t n)
{
    if (b->full || b->len + n + WP_RESERVE >= b->size) {
        b->full = true;
        return;
    }
    memcpy(b->buf + b->len, s, n);
    b->len += n;
    b->buf[b->len] = 0;
}

static void puts_(wp_buf *b, const char *s)
{
    put(b, s, strlen(s));
}

static void putf(wp_buf *b, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static void putf(wp_buf *b, const char *fmt, ...)
{
    char tmp[256];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(tmp, sizeof(tmp), fmt, ap);
    va_end(ap);
    if (n < 0 || n >= (int)sizeof(tmp)) {
        b->full = true;
        return;
    }
    put(b, tmp, (size_t)n);
}

// Takes back what went out since mark, after the buffer filled part way
// through something.
static void rollback(wp_buf *b, size_t mark)
{
    b->len = mark;
    b->buf[mark] = 0;
}

// Closing tags, into the reserve if need be.
static void put_end(wp_buf *b, const char *s)
{
    size_t n = strlen(s);
    if (b->len + n < b->size) {
        memcpy(b->buf + b->len, s, n);
        b->len += n;
        b->buf[b->len] = 0;
    }
}

// Windows-1252 text, escaped.
static void put_esc(wp_buf *b, const char *s, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        switch (s[i]) {
        case '&':
            puts_(b, "&amp;");
            break;
        case '<':
            puts_(b, "&lt;");
            break;
        case '>':
            puts_(b, "&gt;");
            break;
        case '"':
            puts_(b, "&quot;");
            break;
        default:
            put(b, s + i, 1);
        }
    }
}

static void put_cp(wp_buf *b, uint32_t cp)
{
    char c[3];
    size_t n = cs_to_1252(cp, c);
    put_esc(b, c, n);
}

// UTF-8 text as Windows-1252, escaped.
static void put_utf8(wp_buf *b, const char *s, size_t n)
{
    cs_dec d;
    cs_dec_init(&d, CS_UTF8);
    for (size_t i = 0; i < n; i++) {
        uint32_t cp[4];
        int k = cs_dec_byte(&d, (uint8_t)s[i], cp);
        for (int m = 0; m < k; m++) {
            put_cp(b, cp[m]);
        }
    }
}

// <a href="..."> for an absolute address, as the PDA should get it.
static void put_href(wp_buf *b, const wp_ctx *c, const char *abs)
{
    char out[URLX_MAX * 3 + 16];
    if (!urlx_rewrite(abs, c->mode, out, sizeof(out))) {
        out[0] = 0;
    }
    puts_(b, "<a href=\"");
    put_esc(b, out, strlen(out));
    puts_(b, "\">");
}

static void put_article(wp_buf *b, const wp_ctx *c, const char *lang, const char *title, size_t tlen,
                        const char *text, size_t text_len)
{
    char abs[URLX_MAX];
    if (!wp_article_url(lang, title, tlen, abs, sizeof(abs))) {
        put_utf8(b, text, text_len);
        return;
    }
    put_href(b, c, abs);
    put_utf8(b, text, text_len);
    puts_(b, "</a>");
}

// A title for showing: the normalized one, or the title with '_' as ' '.
static void shown_title(const wp_item *it, char *out, size_t size)
{
    snprintf(out, size, "%s", it->norm[0] ? it->norm : it->title);
    for (char *p = out; *p; p++) {
        if (*p == '_') {
            *p = ' ';
        }
    }
}

static void put_item(wp_buf *b, const wp_ctx *c, const wp_item *it)
{
    char shown[WP_TITLE_MAX];
    shown_title(it, shown, sizeof(shown));
    put_article(b, c, c->lang, it->title, strlen(it->title), shown, strlen(shown));
}

static void site_url(char *out, size_t size, const char *lang, const char *path)
{
    snprintf(out, size, "https://%s.wikipedia.org%s", lang, path);
}

// The search box, then Today, Random, History and the portal.
static void put_nav(wp_buf *b, const wp_ctx *c, const char *words, bool portal_link)
{
    char abs[URLX_MAX];
    site_url(abs, sizeof(abs), c->lang, "/wiki/Special:Search");
    if (c->mode == URLX_GO) {
        puts_(b, "<form action=\"/go\"><input type=\"hidden\" name=\"_u\" value=\"");
        put_esc(b, abs, strlen(abs));
        puts_(b, "\"><input type=\"hidden\" name=\"_e\" value=\"u\">");
    } else {
        char out[URLX_MAX * 3 + 16];
        if (!urlx_rewrite(abs, c->mode, out, sizeof(out))) {
            out[0] = 0;
        }
        puts_(b, "<form action=\"");
        put_esc(b, out, strlen(out));
        puts_(b, "\">");
    }
    puts_(b, "<input type=\"text\" name=\"search\" size=\"20\"");
    if (words && *words) {
        puts_(b, " value=\"");
        put_utf8(b, words, strlen(words));
        puts_(b, "\"");
    }
    puts_(b, "> <input type=\"submit\" value=\"Search\"></form>\n<p>");
    site_url(abs, sizeof(abs), c->lang, "/");
    put_href(b, c, abs);
    puts_(b, "Today</a> | ");
    site_url(abs, sizeof(abs), c->lang, "/wiki/Special:Random");
    put_href(b, c, abs);
    puts_(b, "Random</a> | ");
    put_href(b, c, "https://www.wikipedia.org/history");
    puts_(b, "History</a>");
    if (portal_link) {
        puts_(b, " | ");
        put_href(b, c, "https://www.wikipedia.org/");
        puts_(b, "Languages</a>");
    }
    puts_(b, "</p>\n");
}

void wp_portal_page(const wp_ctx *c, const char *note, wp_buf *b)
{
    snprintf(b->title, sizeof(b->title), "Wikipedia");
    puts_(b, "<h2>Wikipedia</h2>\n");
    size_t nav = b->len;
    put_nav(b, c, NULL, false);
    if (b->full) {
        rollback(b, nav);
    }
    if (note) {
        puts_(b, "<p>");
        puts_(b, note);
        puts_(b, "</p>\n");
    }
    puts_(b, "<p>Language:");
    for (int i = 0; i < wp_nlangs; i++) {
        puts_(b, i ? " | " : " ");
        if (!strcmp(wp_langs[i].code, c->lang)) {
            puts_(b, "<b>");
            put_esc(b, wp_langs[i].name, strlen(wp_langs[i].name));
            puts_(b, "</b>");
        } else {
            char abs[64];
            snprintf(abs, sizeof(abs), "https://www.wikipedia.org/?lang=%s", wp_langs[i].code);
            put_href(b, c, abs);
            put_esc(b, wp_langs[i].name, strlen(wp_langs[i].name));
            puts_(b, "</a>");
        }
    }
    put_end(b, "</p>\n");
}

// --- HTML from the API (news stories, search snippets) ---

static bool tag_is(const char *t, size_t n, const char *name)
{
    size_t k = strlen(name);
    return n >= k && !strncasecmp(t, name, k) && (n == k || t[k] == ' ' || t[k] == '/' || t[k] == '\t' || t[k] == '\n');
}

// The value of attribute name in a tag's text, or NULL.
static const char *tag_attr(const char *t, size_t n, const char *name, size_t *len)
{
    size_t k = strlen(name);
    for (size_t i = 1; i + k + 2 <= n; i++) {
        if ((t[i - 1] == ' ' || t[i - 1] == '\t' || t[i - 1] == '\n') && !strncasecmp(t + i, name, k) &&
            t[i + k] == '=' && (t[i + k + 1] == '"' || t[i + k + 1] == '\'')) {
            char q = t[i + k + 1];
            const char *v = t + i + k + 2;
            const char *e = memchr(v, q, (size_t)(t + n - v));
            if (!e) {
                return NULL;
            }
            *len = (size_t)(e - v);
            return v;
        }
    }
    return NULL;
}

// An entity at s (after its '&'), as a code point; *used is its length
// with the ';'. 0 if it isn't one we know.
static uint32_t entity(const char *s, size_t n, size_t *used)
{
    static const struct {
        const char *name;
        uint32_t cp;
    } names[] = {{"amp", '&'}, {"lt", '<'}, {"gt", '>'}, {"quot", '"'}, {"apos", '\''}, {"nbsp", 0xa0},
                 {"ndash", 0x2013}, {"mdash", 0x2014}};
    const char *semi = memchr(s, ';', n < 12 ? n : 12);
    if (!semi) {
        return 0;
    }
    size_t k = (size_t)(semi - s);
    *used = k + 1;
    if (k >= 2 && s[0] == '#') {
        bool x = s[1] == 'x' || s[1] == 'X';
        uint32_t v = 0;
        for (size_t i = x ? 2 : 1; i < k; i++) {
            int d = x ? hexv(s[i]) : (s[i] >= '0' && s[i] <= '9' ? s[i] - '0' : -1);
            if (d < 0 || v > 0x10ffff) {
                return 0;
            }
            v = v * (x ? 16 : 10) + (uint32_t)d;
        }
        return v && v <= 0x10ffff ? v : 0;
    }
    for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
        if (strlen(names[i].name) == k && !memcmp(s, names[i].name, k)) {
            return names[i].cp;
        }
    }
    return 0;
}

// A link's title from "./Title#part", percent-decoded. False if it isn't
// a link to another article.
static bool href_title(const char *h, size_t n, char *out, size_t size)
{
    if (n < 3 || memcmp(h, "./", 2)) {
        return false;
    }
    h += 2;
    n -= 2;
    size_t k = 0;
    while (k < n && h[k] != '#' && h[k] != '?') {
        k++;
    }
    // &amp; in an attribute is a plain '&'.
    char raw[WP_TITLE_MAX * 2];
    size_t r = 0;
    for (size_t i = 0; i < k; i++) {
        if (r + 1 >= sizeof(raw)) {
            return false;
        }
        if (h[i] == '&' && k - i >= 5 && !memcmp(h + i, "&amp;", 5)) {
            raw[r++] = '&';
            i += 4;
        } else {
            raw[r++] = h[i];
        }
    }
    return r && decode_text(raw, r, false, out, size) && *out;
}

// HTML from the API as plain text with its article links (links) and
// search matches in bold (marks). Other tags are dropped.
static void put_html(wp_buf *b, const wp_ctx *c, const char *s, size_t n, bool links, bool marks)
{
    cs_dec d;
    cs_dec_init(&d, CS_UTF8);
    bool in_a = false;
    int bold = 0, ital = 0;
    uint32_t spans = 0;     // a bit per open span, set for a match
    int span_depth = 0;
    for (size_t i = 0; i < n;) {
        char ch = s[i];
        if (ch == '<') {
            if (n - i >= 4 && !memcmp(s + i, "<!--", 4)) {
                const char *e = NULL;
                for (size_t k = i + 4; k + 3 <= n; k++) {
                    if (!memcmp(s + k, "-->", 3)) {
                        e = s + k;
                        break;
                    }
                }
                if (!e) {
                    break;
                }
                i = (size_t)(e - s) + 3;
                continue;
            }
            const char *e = memchr(s + i, '>', n - i);
            if (!e) {
                break;
            }
            const char *t = s + i + 1;
            size_t tl = (size_t)(e - t);
            bool close = tl && t[0] == '/';
            if (close) {
                t++;
                tl--;
            }
            if (tag_is(t, tl, "a") && links) {
                if (close && in_a) {
                    puts_(b, "</a>");
                    in_a = false;
                } else if (!close && !in_a) {
                    size_t hl;
                    const char *h = tag_attr(t, tl, "href", &hl);
                    char title[WP_TITLE_MAX], abs[URLX_MAX];
                    if (h && href_title(h, hl, title, sizeof(title)) &&
                        wp_article_url(c->lang, title, strlen(title), abs, sizeof(abs))) {
                        put_href(b, c, abs);
                        in_a = true;
                    }
                }
            } else if (tag_is(t, tl, "b") || tag_is(t, tl, "strong")) {
                if (close && bold) {
                    puts_(b, "</b>");
                    bold--;
                } else if (!close) {
                    puts_(b, "<b>");
                    bold++;
                }
            } else if (tag_is(t, tl, "i") || tag_is(t, tl, "em")) {
                if (close && ital) {
                    puts_(b, "</i>");
                    ital--;
                } else if (!close) {
                    puts_(b, "<i>");
                    ital++;
                }
            } else if (tag_is(t, tl, "span") && marks) {
                if (close && span_depth) {
                    span_depth--;
                    if (span_depth < 32 && (spans >> span_depth) & 1) {
                        spans &= ~(1u << span_depth);
                        puts_(b, "</b>");
                    }
                } else if (!close) {
                    size_t cl;
                    const char *cv = tag_attr(t, tl, "class", &cl);
                    bool match = false;
                    for (size_t k = 0; cv && k + 11 <= cl && !match; k++) {
                        match = !memcmp(cv + k, "searchmatch", 11);
                    }
                    if (match && span_depth < 32) {
                        spans |= 1u << span_depth;
                        puts_(b, "<b>");
                    }
                    span_depth++;
                }
            } else if (tag_is(t, tl, "br")) {
                puts_(b, "<br>");
            }
            i = (size_t)(e - s) + 1;
            continue;
        }
        if (ch == '&') {
            size_t used;
            uint32_t cp = entity(s + i + 1, n - i - 1, &used);
            if (cp) {
                put_cp(b, cp);
                i += used + 1;
                continue;
            }
        }
        uint32_t cp[4];
        int k = cs_dec_byte(&d, (uint8_t)ch, cp);
        for (int m = 0; m < k; m++) {
            put_cp(b, cp[m]);
        }
        i++;
    }
    for (; span_depth > 0; span_depth--) {
        if (span_depth <= 32 && (spans >> (span_depth - 1)) & 1) {
            put_end(b, "</b>");
        }
    }
    if (in_a) {
        put_end(b, "</a>");
    }
    for (; bold; bold--) {
        put_end(b, "</b>");
    }
    for (; ital; ital--) {
        put_end(b, "</i>");
    }
}

// --- Feed ---

static bool is_lower_ascii(uint8_t c)
{
    return c >= 'a' && c <= 'z';
}

// The bytes of s up to the end of its k-th sentence: a '.', '!' or '?'
// with a space after it and no small letter after that, and not after a
// one-letter word such as an initial.
static size_t sentences(const char *s, size_t n, int k)
{
    for (size_t i = 1; i + 1 < n; i++) {
        if ((s[i] == '.' || s[i] == '!' || s[i] == '?') && s[i + 1] == ' ') {
            size_t j = i + 2;
            if (j < n && is_lower_ascii((uint8_t)s[j])) {
                continue;
            }
            bool initial = s[i] == '.' && (i == 1 || s[i - 2] == ' ') && s[i - 1] >= 'A' && s[i - 1] <= 'Z';
            if (initial) {
                continue;
            }
            if (--k == 0) {
                return i + 1;
            }
        }
    }
    return n;
}

static void feed_cb(void *user, jx *j, jx_event ev, const char *v, size_t n)
{
    wp_feed *f = user;
    if (ev != JX_STR && ev != JX_STR_PART && ev != JX_NUM) {
        return;
    }
    bool str = ev != JX_NUM;
    if (j->depth == 2 && !strcmp(j->lv[0].key, "tfa") && str) {
        if (jx_match(j, "tfa.title")) {
            app_str(f->tfa.title, sizeof(f->tfa.title), v, n);
        } else if (jx_match(j, "tfa.normalizedtitle")) {
            app_str(f->tfa.norm, sizeof(f->tfa.norm), v, n);
        } else if (jx_match(j, "tfa.extract")) {
            app(f->extract, &f->extract_len, sizeof(f->extract), v, n);
        }
        return;
    }
    if (str && (jx_match(j, "mostread.articles.*.title") || jx_match(j, "mostread.articles.*.normalizedtitle"))) {
        uint32_t i = j->lv[2].index;
        if (i < WP_READ_MAX) {
            wp_item *it = &f->read[i];
            bool norm = j->lv[3].key[0] == 'n';
            app_str(norm ? it->norm : it->title, WP_TITLE_MAX, v, n);
            if ((int)i + 1 > f->nread) {
                f->nread = (int)i + 1;
            }
        }
        return;
    }
    if (str && jx_match(j, "news.*.story")) {
        uint32_t i = j->lv[1].index;
        if (i < WP_NEWS_MAX) {
            app(f->news[i], &f->news_len[i], WP_NEWS_LEN, v, n);
            if ((int)i + 1 > f->nnews) {
                f->nnews = (int)i + 1;
            }
        }
        return;
    }
    if (j->depth >= 2 && !strcmp(j->lv[0].key, "onthisday") && j->lv[0].arr == false && j->lv[1].arr) {
        uint32_t i = j->lv[1].index;
        if (i >= WP_DAY_MAX) {
            return;
        }
        bool any = false;
        if (str && jx_match(j, "onthisday.*.text")) {
            app(f->day[i].text, &f->day[i].text_len, WP_DAY_LEN, v, n);
            any = true;
        } else if (!str && jx_match(j, "onthisday.*.year")) {
            f->day[i].has_year = true;
            f->day[i].year = strtol(v, NULL, 10);
            any = true;
        } else if (str && (jx_match(j, "onthisday.*.pages.*.title") ||
                           jx_match(j, "onthisday.*.pages.*.normalizedtitle"))) {
            uint32_t p = j->lv[3].index;
            if (p < 2) {
                wp_item *it = &f->day[i].page[p];
                app_str(j->lv[4].key[0] == 'n' ? it->norm : it->title, WP_TITLE_MAX, v, n);
                if ((int)p + 1 > f->day[i].npages) {
                    f->day[i].npages = (int)p + 1;
                }
            }
        }
        if (any && (int)i + 1 > f->nday) {
            f->nday = (int)i + 1;
        }
    }
}

void wp_feed_init(wp_feed *f)
{
    memset(f, 0, sizeof(*f));
    jx_init(&f->j, feed_cb, f);
}

bool wp_feed_empty(const wp_feed *f)
{
    if (f->tfa.title[0]) {
        return false;
    }
    for (int i = 0; i < f->nread; i++) {
        if (f->read[i].title[0]) {
            return false;
        }
    }
    for (int i = 0; i < f->nnews; i++) {
        if (f->news_len[i]) {
            return false;
        }
    }
    for (int i = 0; i < f->nday; i++) {
        if (f->day[i].text_len) {
            return false;
        }
    }
    return true;
}

void wp_feed_page(const wp_feed *f, const wp_ctx *c, const char *date, wp_buf *b)
{
    snprintf(b->title, sizeof(b->title), "Wikipedia, %s", date);
    size_t nav = b->len;
    put_nav(b, c, NULL, true);
    if (b->full) {
        rollback(b, nav);
    }
    size_t mark;
    if (f->tfa.title[0]) {
        mark = b->len;
        puts_(b, "<h3>Featured article</h3>\n<p><b>");
        put_item(b, c, &f->tfa);
        puts_(b, "</b>");
        if (f->extract_len) {
            puts_(b, "<br>");
            put_utf8(b, f->extract, sentences(f->extract, f->extract_len, 2));
        }
        puts_(b, "</p>\n");
        if (b->full) {
            rollback(b, mark);
        }
    }
    int shown = 0;
    for (int i = 0; i < f->nread && !b->full; i++) {
        if (!f->read[i].title[0]) {
            continue;
        }
        if (!shown++) {
            puts_(b, "<h3>Trending</h3>\n<ol>\n");
        }
        mark = b->len;
        puts_(b, "<li>");
        put_item(b, c, &f->read[i]);
        puts_(b, "</li>\n");
        if (b->full) {
            rollback(b, mark);
        }
    }
    if (shown) {
        put_end(b, "</ol>\n");
    }
    shown = 0;
    for (int i = 0; i < f->nnews && !b->full; i++) {
        if (!f->news_len[i]) {
            continue;
        }
        if (!shown++) {
            puts_(b, "<h3>In the news</h3>\n<ul>\n");
        }
        mark = b->len;
        puts_(b, "<li>");
        put_html(b, c, f->news[i], f->news_len[i], true, false);
        puts_(b, "</li>\n");
        if (b->full) {
            rollback(b, mark);
        }
    }
    if (shown) {
        put_end(b, "</ul>\n");
    }
    shown = 0;
    for (int i = 0; i < f->nday && !b->full; i++) {
        const wp_day *d = &f->day[i];
        if (!d->text_len) {
            continue;
        }
        if (!shown++) {
            puts_(b, "<h3>On this day</h3>\n<ul>\n");
        }
        mark = b->len;
        puts_(b, "<li>");
        if (d->has_year) {
            if (d->year < 0) {
                putf(b, "<b>%ld BC</b> ", -d->year);
            } else {
                putf(b, "<b>%ld</b> ", d->year);
            }
        }
        put_utf8(b, d->text, d->text_len);
        int np = 0;
        for (int p = 0; p < d->npages; p++) {
            if (d->page[p].title[0]) {
                puts_(b, np++ ? ", " : " (");
                put_item(b, c, &d->page[p]);
            }
        }
        if (np) {
            puts_(b, ")");
        }
        puts_(b, "</li>\n");
        if (b->full) {
            rollback(b, mark);
        }
    }
    if (shown) {
        put_end(b, "</ul>\n");
    }
}

// --- Search ---

static void search_cb(void *user, jx *j, jx_event ev, const char *v, size_t n)
{
    wp_search *s = user;
    bool str = ev == JX_STR || ev == JX_STR_PART;
    if (str && jx_match(j, "error.info")) {
        app_str(s->error, sizeof(s->error), v, n);
        return;
    }
    if (j->depth != 4 || !jx_match(j, "query.pages.*.*")) {
        return;
    }
    uint32_t i = j->lv[2].index;
    if (i >= WP_RESULTS_MAX) {
        return;
    }
    const char *key = j->lv[3].key;
    if (str && !strcmp(key, "title")) {
        app_str(s->r[i].title, WP_TITLE_MAX, v, n);
    } else if (str && !strcmp(key, "snippet")) {
        app(s->r[i].snippet, &s->r[i].snippet_len, WP_SNIPPET_LEN, v, n);
    } else if (ev == JX_NUM && !strcmp(key, "index")) {
        s->r[i].index = strtol(v, NULL, 10);
    } else {
        return;
    }
    if ((int)i + 1 > s->n) {
        s->n = (int)i + 1;
    }
}

void wp_search_init(wp_search *s)
{
    memset(s, 0, sizeof(*s));
    jx_init(&s->j, search_cb, s);
}

void wp_search_page(const wp_search *s, const wp_ctx *c, const char *words, wp_buf *b)
{
    char w1252[96];
    to_1252(words, strlen(words), w1252, sizeof(w1252));
    snprintf(b->title, sizeof(b->title), "Search: %s", w1252);
    size_t nav = b->len;
    put_nav(b, c, words, true);
    if (b->full) {
        rollback(b, nav);
    }
    if (s->error[0]) {
        puts_(b, "<p>Wikipedia couldn't search: ");
        put_utf8(b, s->error, strlen(s->error));
        put_end(b, "</p>\n");
        return;
    }
    // Pages come in page id order; index is the result's rank.
    int order[WP_RESULTS_MAX], n = 0;
    for (int i = 0; i < s->n; i++) {
        if (!s->r[i].title[0]) {
            continue;
        }
        int k = n++;
        while (k > 0 && s->r[order[k - 1]].index > s->r[i].index) {
            order[k] = order[k - 1];
            k--;
        }
        order[k] = i;
    }
    if (!n) {
        puts_(b, "<p>No results for <b>");
        put_utf8(b, words, strlen(words));
        put_end(b, "</b>.</p>\n");
        return;
    }
    for (int k = 0; k < n && !b->full; k++) {
        const wp_result *r = &s->r[order[k]];
        size_t mark = b->len;
        puts_(b, "<p>");
        put_article(b, c, c->lang, r->title, strlen(r->title), r->title, strlen(r->title));
        if (r->snippet_len) {
            puts_(b, "<br>");
            put_html(b, c, r->snippet, r->snippet_len, false, true);
        }
        puts_(b, "</p>\n");
        if (b->full) {
            rollback(b, mark);
        }
    }
}

// --- Namespaces ---

static bool ns_list_has(const char *list, size_t len, const char *name, size_t n)
{
    size_t i = 0;
    while (i < len) {
        size_t e = i;
        while (e < len && list[e] != '\n') {
            e++;
        }
        if (e - i == n && !strncasecmp(list + i, name, n)) {
            return true;
        }
        i = e + 1;
    }
    return false;
}

bool wp_title_is_article(const char *title, const wp_ns *ns)
{
    static const char eng[] =
        "Talk\nUser\nWikipedia\nWP\nProject\nFile\nImage\nMediaWiki\nTemplate\nHelp\nCategory\nPortal\nDraft\n"
        "Module\nTimedText\nBook\nEducation Program\nGadget\nGadget definition\nTopic\nSpecial\nMedia\n";
    static const char talked[] =
        "User\nWikipedia\nWP\nProject\nFile\nImage\nMediaWiki\nTemplate\nHelp\nCategory\nPortal\nDraft\n"
        "Module\nTimedText\nBook\nEducation Program\nGadget\nGadget definition\nTopic\n";
    const char *c = strchr(title, ':');
    if (!c) {
        return true;
    }
    char name[64];
    size_t n = 0;
    const char *p = title;
    while (p < c && (*p == ' ' || *p == '_')) {
        p++;
    }
    while (p < c && n < sizeof(name) - 1) {
        name[n++] = *p == '_' ? ' ' : *p;
        p++;
    }
    if (p < c) {
        return true;
    }
    while (n && name[n - 1] == ' ') {
        n--;
    }
    name[n] = 0;
    if (!n) {
        return true;
    }
    if (ns_list_has(eng, sizeof(eng) - 1, name, n)) {
        return false;
    }
    if (n > 5 && !strcasecmp(name + n - 5, " talk") && ns_list_has(talked, sizeof(talked) - 1, name, n - 5)) {
        return false;
    }
    return !(ns && ns_list_has(ns->names, ns->len, name, n));
}

// --- Single queries ---

static void query_cb(void *user, jx *j, jx_event ev, const char *v, size_t n)
{
    wp_query *q = user;
    bool str = ev == JX_STR || ev == JX_STR_PART;
    if (str && jx_match(j, "query.pages.0.title")) {
        app_str(q->title, sizeof(q->title), v, n);
        q->any = true;
    } else if (ev == JX_TRUE && (jx_match(j, "query.pages.0.missing") || jx_match(j, "query.pages.0.invalid"))) {
        q->missing = true;
    } else if (str && jx_match(j, "query.general.mainpage")) {
        app_str(q->mainpage, sizeof(q->mainpage), v, n);
    } else if (ev == JX_NUM && (jx_match(j, "query.namespaces.*.id") || jx_match(j, "query.namespacealiases.*.id"))) {
        q->ns_id = atoi(v);
    } else if (ev == JX_STR && q->ns_id != 0 &&
               (jx_match(j, "query.namespaces.*.name") || jx_match(j, "query.namespaces.*.canonical") ||
                jx_match(j, "query.namespacealiases.*.alias"))) {
        // Names are '_' as spaces; a name that doesn't fit is left out.
        if (n && q->ns.len + n + 1 < sizeof(q->ns.names)) {
            for (size_t i = 0; i < n; i++) {
                q->ns.names[q->ns.len++] = v[i] == '_' ? ' ' : v[i];
            }
            q->ns.names[q->ns.len++] = '\n';
        }
    } else if (str && jx_match(j, "error.info")) {
        app_str(q->error, sizeof(q->error), v, n);
    }
}

void wp_query_init(wp_query *q)
{
    memset(q, 0, sizeof(*q));
    jx_init(&q->j, query_cb, q);
}

// --- History ---

bool wp_hist_add(wp_hist *h, const char *lang, const char *title)
{
    char t[WP_TITLE_MAX];
    snprintf(t, sizeof(t), "%s", title);
    for (char *p = t; *p; p++) {
        if (*p == '_') {
            *p = ' ';
        } else if ((uint8_t)*p < 0x20) {
            return false;
        }
    }
    if (!*t || strlen(lang) > WP_LANG_MAX) {
        return false;
    }
    int at = -1;
    for (int i = 0; i < h->n; i++) {
        if (!strcmp(h->it[i].lang, lang) && !strcmp(h->it[i].title, t)) {
            at = i;
            break;
        }
    }
    if (at == 0) {
        return false;
    }
    if (at < 0) {
        at = h->n < WP_HIST_MAX ? h->n++ : WP_HIST_MAX - 1;
    }
    memmove(&h->it[1], &h->it[0], (size_t)at * sizeof(h->it[0]));
    strcpy(h->it[0].lang, lang);
    strcpy(h->it[0].title, t);
    return true;
}

size_t wp_hist_save(const wp_hist *h, char *out, size_t size)
{
    size_t o = 0;
    for (int i = 0; i < h->n; i++) {
        size_t ll = strlen(h->it[i].lang), tl = strlen(h->it[i].title);
        if (o + ll + tl + 2 > size) {
            break;
        }
        memcpy(out + o, h->it[i].lang, ll);
        o += ll;
        out[o++] = '\t';
        memcpy(out + o, h->it[i].title, tl);
        o += tl;
        out[o++] = '\n';
    }
    return o;
}

void wp_hist_load(wp_hist *h, const char *in, size_t len)
{
    h->n = 0;
    size_t i = 0;
    while (i < len && h->n < WP_HIST_MAX) {
        size_t e = i;
        while (e < len && in[e] != '\n') {
            e++;
        }
        const char *tab = memchr(in + i, '\t', e - i);
        if (tab) {
            size_t ll = (size_t)(tab - (in + i));
            size_t tl = (size_t)(in + e - tab - 1);
            bool ok = wp_lang_valid(in + i, ll) && tl && tl < WP_TITLE_MAX && utf8_valid((const uint8_t *)tab + 1, tl);
            for (size_t k = 0; ok && k < tl; k++) {
                ok = (uint8_t)tab[1 + k] >= 0x20;
            }
            if (ok) {
                wp_hist_item *it = &h->it[h->n++];
                memcpy(it->lang, in + i, ll);
                it->lang[ll] = 0;
                memcpy(it->title, tab + 1, tl);
                it->title[tl] = 0;
            }
        }
        i = e + 1;
    }
}

void wp_hist_page(const wp_hist *h, const wp_ctx *c, wp_buf *b)
{
    snprintf(b->title, sizeof(b->title), "Wikipedia history");
    size_t nav = b->len;
    put_nav(b, c, NULL, true);
    if (b->full) {
        rollback(b, nav);
    }
    puts_(b, "<h3>History</h3>\n");
    if (!h->n) {
        put_end(b, "<p>Nothing opened yet.</p>\n");
        return;
    }
    puts_(b, "<ul>\n");
    for (int i = 0; i < h->n && !b->full; i++) {
        size_t mark = b->len;
        const wp_hist_item *it = &h->it[i];
        puts_(b, "<li>");
        put_article(b, c, it->lang, it->title, strlen(it->title), it->title, strlen(it->title));
        if (strcmp(it->lang, c->lang)) {
            putf(b, " (%s)", it->lang);
        }
        puts_(b, "</li>\n");
        if (b->full) {
            rollback(b, mark);
        }
    }
    put_end(b, "</ul>\n");
    if (!b->full) {
        puts_(b, "<p>");
        put_href(b, c, "https://www.wikipedia.org/history?clear=1");
        puts_(b, "Clear history</a></p>\n");
    }
}

size_t wp_wrap(char *out, size_t size, const char *title, const char *body, size_t body_len)
{
    wp_buf b;
    wp_buf_init(&b, out, size);
    // The reserve is for the closing tags only.
    b.size = size;
    puts_(&b, "<html><head><title>");
    put_esc(&b, title, strlen(title));
    puts_(&b, "</title></head><body>\n");
    size_t room = b.size > b.len + WP_RESERVE + 1 ? b.size - b.len - WP_RESERVE - 1 : 0;
    put(&b, body, body_len < room ? body_len : room);
    put_end(&b, "</body></html>\n");
    return b.len;
}

// --- Output for the article pages (wikiart.c, wikitext.c) ---

void wp_put(wp_buf *b, const char *s, size_t n)
{
    put(b, s, n);
}

void wp_puts(wp_buf *b, const char *s)
{
    puts_(b, s);
}

void wp_put_end(wp_buf *b, const char *s)
{
    put_end(b, s);
}

void wp_put_esc(wp_buf *b, const char *s, size_t n)
{
    put_esc(b, s, n);
}

void wp_put_cp(wp_buf *b, uint32_t cp)
{
    put_cp(b, cp);
}

void wp_put_utf8(wp_buf *b, const char *s, size_t n)
{
    put_utf8(b, s, n);
}

void wp_put_href(wp_buf *b, const wp_ctx *c, const char *abs)
{
    put_href(b, c, abs);
}

void wp_put_article(wp_buf *b, const wp_ctx *c, const char *title, size_t tlen, const char *text, size_t text_len)
{
    put_article(b, c, c->lang, title, tlen, text, text_len);
}

void wp_put_html(wp_buf *b, const char *s, size_t n)
{
    wp_ctx c = {.mode = URLX_GO, .lang = "en"};
    put_html(b, &c, s, n, false, false);
}

void wp_put_nav(wp_buf *b, const wp_ctx *c)
{
    put_nav(b, c, NULL, true);
}

void wp_to_1252(const char *s, size_t n, char *out, size_t size)
{
    to_1252(s, n, out, size);
}
