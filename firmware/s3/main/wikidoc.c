// SPDX-License-Identifier: GPL-3.0-or-later
// See wikidoc.h. The converter's HTML has only these tags: h2 to h5, p,
// br, b, i, code, pre, blockquote, hr, ul, ol, li, dl, dt, dd, table, tr,
// td, th, a and img, and the entities put_esc writes (wikipage.c).
#include "wikidoc.h"
#include <stdio.h>
#include <string.h>
#include "charset.h"

void wd_init(wd_doc *d, char *buf, size_t size, pd_mark *marks, int marks_max)
{
    memset(d, 0, sizeof(*d));
    d->buf = buf;
    d->cap = size;
    d->max = size > WD_SLACK ? size - WD_SLACK : size / 2;
    d->marks = marks;
    d->marks_max = marks ? marks_max : 0;
    d->nl = 2;      // nothing yet: no blank lines at the top
}

static void put(wd_doc *d, char c)
{
    if (d->len >= d->max) {
        d->cut = true;
        return;
    }
    d->buf[d->len++] = c;
    d->nl = c == '\n' ? d->nl + 1 : 0;
}

// Past the cut, into the slack.
static void put_slack(wd_doc *d, char c)
{
    if (d->len < d->cap) {
        d->buf[d->len++] = c;
        d->nl = c == '\n' ? d->nl + 1 : 0;
    }
}

// At least n line ends at the end of the text, none at its start.
static void brk(wd_doc *d, int n)
{
    d->sp = false;
    while (d->len && d->nl < n && !d->cut) {
        put(d, '\n');
    }
}

static uint8_t upper(uint8_t c)
{
    if ((c >= 'a' && c <= 'z') || (c >= 0xe0 && c <= 0xfe && c != 0xf7)) {
        return c - 0x20;
    }
    switch (c) {
    case 0x9a:      // s caron
    case 0x9c:      // oe
    case 0x9e:      // z caron
        return c - 0x10;
    case 0xff:      // y diaeresis
        return 0x9f;
    default:
        return c;
    }
}

// A character of text.
static void ch(wd_doc *d, uint8_t c)
{
    if (d->sep) {
        put(d, ',');
        put(d, ' ');
        d->sep = false;
        d->sp = false;
    }
    if (d->sp && !d->nl) {
        put(d, ' ');
    }
    d->sp = false;
    d->row_text = true;
    put(d, (char)(d->upper ? upper(c) : c));
}

static bool is_ws(char c)
{
    return c == ' ' || c == '\t' || c == '\n' || c == '\r';
}

// An entity at s (starting with '&'): its character, and *used. 0 if it
// isn't one.
static uint32_t entity(const char *s, size_t n, size_t *used)
{
    static const struct {
        const char *name;
        uint32_t cp;
    } names[] = {{"amp", '&'}, {"lt", '<'}, {"gt", '>'}, {"quot", '"'}, {"apos", '\''}, {"nbsp", 0xa0},
                 {"ndash", 0x2013}, {"mdash", 0x2014}, {"#039", '\''}};
    size_t e = 1;
    while (e < n && e < 10 && s[e] != ';') {
        e++;
    }
    if (e >= n || s[e] != ';' || e < 2) {
        return 0;
    }
    *used = e + 1;
    const char *nm = s + 1;
    size_t nl = e - 1;
    for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
        if (strlen(names[i].name) == nl && !memcmp(names[i].name, nm, nl)) {
            return names[i].cp;
        }
    }
    if (nm[0] == '#') {
        uint32_t v = 0;
        bool hex = nl > 1 && (nm[1] == 'x' || nm[1] == 'X');
        for (size_t i = hex ? 2 : 1; i < nl; i++) {
            char c = nm[i];
            int dg = c >= '0' && c <= '9' ? c - '0' : hex && c >= 'a' && c <= 'f' ? c - 'a' + 10 :
                     hex && c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
            if (dg < 0 || v > 0x10ffff) {
                return 0;
            }
            v = v * (hex ? 16 : 10) + (uint32_t)dg;
        }
        return v;
    }
    return 0;
}

static void indent(wd_doc *d, int n)
{
    for (int i = 0; i < n; i++) {
        put(d, ' ');
    }
}

static void tag(wd_doc *d, const char *nm, size_t nl, bool close)
{
#define IS(w) (nl == sizeof(w) - 1 && !memcmp(nm, w, nl))
    if (IS("p") || IS("blockquote") || IS("hr") || IS("table")) {
        brk(d, 2);
    } else if (IS("pre")) {
        brk(d, 2);
        d->pre = !close;
    } else if (nl == 2 && nm[0] == 'h' && nm[1] >= '1' && nm[1] <= '6') {
        brk(d, 2);
        // The converter makes h3 for a level 2 section and h4, h5 for
        // deeper ones, which stay as they are; h2 is a title, as in
        // wikiart's pages.
        d->upper = !close && (nm[1] == '2' || nm[1] == '3');
    } else if (IS("br")) {
        brk(d, 1);
    } else if (IS("ul") || IS("ol") || IS("dl")) {
        if (!close) {
            brk(d, d->depth ? 1 : 2);
            if (d->depth < WD_LIST_DEPTH) {
                d->kind[d->depth] = nm[0];
                d->num[d->depth] = 0;
            }
            d->depth++;
        } else if (d->depth) {
            d->depth--;
            brk(d, d->depth ? 1 : 2);
        }
    } else if (IS("li") && !close) {
        brk(d, 1);
        int lv = d->depth ? d->depth - 1 : 0;
        indent(d, 2 * (lv < WD_LIST_DEPTH ? lv : WD_LIST_DEPTH - 1));
        if (lv < WD_LIST_DEPTH && d->kind[lv] == 'o') {
            char b[16];
            snprintf(b, sizeof(b), "%d. ", ++d->num[lv]);
            for (char *p = b; *p; p++) {
                put(d, *p);
            }
        } else {
            put(d, '-');
            put(d, ' ');
        }
    } else if (IS("dt") && !close) {
        brk(d, 1);
    } else if (IS("dd") && !close) {
        brk(d, 1);
        int lv = d->depth ? d->depth : 1;
        indent(d, 2 * (lv < WD_LIST_DEPTH ? lv : WD_LIST_DEPTH));
    } else if (IS("tr") && !close) {
        brk(d, 1);
        d->row_text = d->sep = false;
    } else if ((IS("td") || IS("th")) && !close) {
        d->sep = d->row_text;
        d->sp = false;
    } else if (IS("tr") && close) {
        d->sep = false;
    }
#undef IS
}

void wd_html(wd_doc *d, const char *s, size_t n)
{
    for (size_t i = 0; i < n && !d->cut; i++) {
        char c = s[i];
        if (c == '<') {
            const char *e = memchr(s + i, '>', n - i);
            if (!e) {
                break;
            }
            size_t a = i + 1;
            bool close = a < (size_t)(e - s) && s[a] == '/';
            a += close;
            size_t z = a;
            while (z < (size_t)(e - s) && ((s[z] >= 'a' && s[z] <= 'z') || (s[z] >= '0' && s[z] <= '9'))) {
                z++;
            }
            tag(d, s + a, z - a, close);
            i = (size_t)(e - s);
        } else if (d->pre && (c == '\n' || c == ' ' || c == '\t')) {
            if (c == '\n') {
                put(d, '\n');
            } else {
                ch(d, ' ');
            }
        } else if (is_ws(c)) {
            d->sp = true;
        } else if (c == '&') {
            size_t used = 0;
            uint32_t cp = entity(s + i, n - i, &used);
            if (!cp) {
                ch(d, '&');
                continue;
            }
            char b[3];
            size_t k = cp == 0xa0 ? (b[0] = ' ', 1) : cs_to_1252(cp, b);
            for (size_t j = 0; j < k; j++) {
                ch(d, (uint8_t)b[j]);
            }
            i += used - 1;
        } else {
            ch(d, (uint8_t)c == 0xa0 ? ' ' : (uint8_t)c);
        }
    }
}

void wd_title(wd_doc *d, const char *title)
{
    char t[WP_TITLE_MAX];
    wp_to_1252(title, strlen(title), t, sizeof(t));
    brk(d, 2);
    for (char *p = t; *p; p++) {
        put(d, *p);
    }
    brk(d, 2);
}

void wd_mark(wd_doc *d, const char *line)
{
    brk(d, 2);
    if (d->cut || d->nmarks >= d->marks_max) {
        return;
    }
    // The line through a small doc of its own: tags and entities go.
    char t[WA_LINE_MAX], plain[WA_LINE_MAX + WD_SLACK];
    wp_to_1252(line, strlen(line), t, sizeof(t));
    wd_doc *x = &(wd_doc){0};
    wd_init(x, plain, sizeof(plain), NULL, 0);
    wd_html(x, t, strlen(t));
    pd_mark *m = &d->marks[d->nmarks++];
    memset(m, 0, sizeof(*m));
    m->off = (uint32_t)d->len;
    size_t k = x->len < PD_MARK_NAME - 1 ? x->len : PD_MARK_NAME - 1;
    memcpy(m->name, plain, k);
}

void wd_note(wd_doc *d, const char *text)
{
    while (d->len && d->nl < 2) {
        put_slack(d, '\n');
    }
    for (const char *p = text; *p; p++) {
        put_slack(d, *p);
    }
    put_slack(d, '\n');
}

void wd_end(wd_doc *d)
{
    if (d->cut) {
        wd_note(d, "(The article was cut here: Pollen saves 512 KB of text at most.)");
    } else if (d->len && !d->nl) {
        put(d, '\n');
    }
    // No blank lines at the end.
    while (d->len > 1 && d->buf[d->len - 1] == '\n' && d->buf[d->len - 2] == '\n') {
        d->len--;
    }
}

void wd_section(wd_doc *d, int k, const char *s, size_t n, const wp_ctx *c, wd_mem *m)
{
    wt_opts o = {.c = c, .captions = false};
    wp_buf h, ib;
    wp_buf_init(&h, m->html, m->hsize);
    wp_buf_init(&ib, m->m.ib, k == 0 ? m->m.ibsize : 0);
    bool big = n > m->m.wsize / 3;
    if (big) {
        n = m->m.wsize / 3;
    }
    wt_convert(s, n, &o, m->m.work, m->m.wsize, &h, k == 0 && m->m.ibsize > WP_RESERVE ? &ib : NULL);
    d->depth = 0;
    d->upper = d->pre = false;
    wd_html(d, h.buf, h.len);
    if ((h.full || big) && !d->cut) {
        brk(d, 2);
        wd_html(d, "(The rest of this section is too long to show.)", 47);
    }
    if (k == 0 && ib.len) {
        brk(d, 2);
        wd_html(d, ib.buf, ib.len);
    }
    brk(d, 2);
}

bool wd_article(wd_doc *d, const wa_article *a, const wp_ctx *c, wd_mem *m, wd_fetch fetch, void *user)
{
    wd_title(d, a->title);
    for (int k = 0; k <= a->nsec && !d->cut; k++) {
        if (k && a->sec[k - 1].hidden) {
            continue;
        }
        const char *s;
        size_t n;
        if (!wa_section_text(a, k, &s, &n)) {
            if (k == 0) {
                s = a->text ? a->text : "";
                n = a->len;
            } else if (!fetch || !fetch(user, a, k, &s, &n)) {
                wd_note(d, "(The rest of the article couldn't be fetched.)");
                wd_end(d);
                return false;
            }
        }
        if (k) {
            wd_mark(d, a->sec[k - 1].line);
        }
        wd_section(d, k, s, n, c, m);
    }
    wd_end(d);
    return true;
}

size_t wd_crlf_size(const wd_doc *d)
{
    size_t n = d->len;
    for (size_t i = 0; i < d->len; i++) {
        n += d->buf[i] == '\n';
    }
    return n;
}

size_t wd_crlf_next(const wd_doc *d, size_t *pos, char *out, size_t size)
{
    size_t o = 0, i = *pos;
    while (i < d->len && o + 2 <= size) {
        if (d->buf[i] == '\n') {
            out[o++] = '\r';
        }
        out[o++] = d->buf[i++];
    }
    *pos = i;
    return o;
}

void wd_file_name(const char *title, const char *ext, char *out, size_t size)
{
    // Windows-1252 letters 0xc0 to 0xff without their accents.
    static const char fold[] = "AAAAAAACEEEEIIIIDNOOOOO_OUUUUYTsaaaaaaaceeeeiiiidnooooo_ouuuuyty";
    char t[WP_TITLE_MAX];
    wp_to_1252(title, strlen(title), t, sizeof(t));
    char base[WD_FILE_BASE + 1];
    size_t k = 0;
    for (const uint8_t *p = (const uint8_t *)t; *p && k < WD_FILE_BASE; p++) {
        char c = (char)*p;
        if (*p >= 0xc0) {
            c = fold[*p - 0xc0];
        }
        bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-';
        if (!ok) {
            c = '_';
        }
        if (c == '_' && (!k || base[k - 1] == '_')) {
            continue;
        }
        base[k++] = c;
    }
    while (k && base[k - 1] == '_') {
        k--;
    }
    base[k] = 0;
    snprintf(out, size, "%s%s", k ? base : "Article", ext);
}

void wd_db_name(const char *title, char out[PD_NAME_MAX + 1])
{
    char t[WP_TITLE_MAX];
    wp_to_1252(title, strlen(title), t, sizeof(t));
    size_t n = strlen(t);
    if (n <= PD_NAME_MAX) {
        memcpy(out, t, n + 1);
        return;
    }
    // Cut: "~" and 4 hex digits of a hash of the whole title (FNV-1a)
    // at the end, so titles that start the same get their own names.
    uint32_t h = 2166136261u;
    for (const uint8_t *p = (const uint8_t *)title; *p; p++) {
        h = (h ^ *p) * 16777619u;
    }
    n = PD_NAME_MAX - 5;
    memcpy(out, t, n);
    snprintf(out + n, 6, "~%04x", (unsigned)((h ^ (h >> 16)) & 0xffff));
}
