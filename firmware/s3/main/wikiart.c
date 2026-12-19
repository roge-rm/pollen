// SPDX-License-Identifier: GPL-3.0-or-later
// See wikiart.h.
#include "wikiart.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include "charset.h"

// --- Readers ---

// Appends a string piece to a field, cut to fit at a whole character.
static void app(char *dst, size_t cap, const char *v, size_t n)
{
    size_t len = strlen(dst);
    size_t room = cap - 1 - len;
    if (n > room) {
        n = room;
        while (n && ((uint8_t)v[n] & 0xc0) == 0x80) {
            n--;
        }
    }
    memcpy(dst + len, v, n);
    dst[len + n] = 0;
}

static void text_add(wa_article *a, const char *v, size_t n)
{
    if (a->cut || a->oom) {
        return;
    }
    if (a->len + n > a->text_max) {
        a->cut = true;
        return;
    }
    if (a->len + n + 1 > a->cap) {
        size_t cap = a->cap ? a->cap * 2 : 16384;
        while (cap < a->len + n + 1) {
            cap *= 2;
        }
        if (cap > a->text_max + 1) {
            cap = a->text_max + 1;
        }
        char *nb = a->grow(a->text, cap);
        if (!nb) {
            a->oom = true;
            return;
        }
        a->text = nb;
        a->cap = cap;
    }
    memcpy(a->text + a->len, v, n);
    a->len += n;
    a->text[a->len] = 0;
}

static void sec_add(wa_article *a)
{
    if (a->cur_skip || a->nsec >= WA_SECS_MAX || a->oom) {
        return;
    }
    if (a->nsec == a->sec_cap) {
        int cap = a->sec_cap ? a->sec_cap * 2 : 32;
        wa_sec *ns = a->grow(a->sec, (size_t)cap * sizeof(wa_sec));
        if (!ns) {
            a->oom = true;
            return;
        }
        a->sec = ns;
        a->sec_cap = cap;
    }
    a->sec[a->nsec++] = a->cur;
}

static long num(const char *v, size_t n, bool *ok)
{
    long x = 0;
    *ok = n > 0 && n < 9;
    for (size_t i = 0; i < n && *ok; i++) {
        *ok = v[i] >= '0' && v[i] <= '9';
        x = x * 10 + (v[i] - '0');
    }
    return x;
}

static void article_cb(void *user, jx *j, jx_event ev, const char *v, size_t n)
{
    wa_article *a = user;
    wa_sec *c = &a->cur;
    bool ok;
    if (ev == JX_STR || ev == JX_STR_PART) {
        if (jx_match(j, "parse.wikitext")) {
            text_add(a, v, n);
        } else if (jx_match(j, "parse.title")) {
            app(a->title, sizeof(a->title), v, n);
        } else if (jx_match(j, "parse.redirects.0.from")) {
            app(a->from, sizeof(a->from), v, n);
        } else if (jx_match(j, "parse.sections.*.line")) {
            app(c->line, sizeof(c->line), v, n);
        } else if (jx_match(j, "parse.sections.*.number")) {
            app(c->number, sizeof(c->number), v, n);
        } else if (jx_match(j, "parse.sections.*.index")) {
            long x = num(v, n, &ok);
            c->index = (uint16_t)x;
            a->cur_skip = a->cur_skip || !ok || x > 65535;
        } else if (jx_match(j, "parse.sections.*.level")) {
            long x = num(v, n, &ok);
            c->level = ok && x < 10 ? (uint8_t)x : 2;
        } else if (jx_match(j, "error.code")) {
            app(a->error, sizeof(a->error), v, n);
        } else if (jx_match(j, "error.info")) {
            app(a->info, sizeof(a->info), v, n);
        }
    } else if (ev == JX_NUM) {
        if (jx_match(j, "parse.sections.*.byteoffset")) {
            long x = num(v, n, &ok);
            c->chars = ok ? (uint32_t)x : WA_NOOFF;
        } else if (jx_match(j, "parse.sections.*.toclevel")) {
            long x = num(v, n, &ok);
            c->toclevel = ok && x < 10 ? (uint8_t)x : 1;
        }
    } else if (ev == JX_OBJ && jx_match(j, "parse.sections.*")) {
        memset(c, 0, sizeof(*c));
        c->chars = c->off = WA_NOOFF;
        c->level = 2;
        c->toclevel = 1;
        a->cur_skip = false;
    } else if (ev == JX_OBJ_END && jx_match(j, "parse.sections.*")) {
        sec_add(a);
    }
}

void wa_article_init(wa_article *a, wa_alloc grow, size_t text_max)
{
    memset(a, 0, sizeof(*a));
    a->grow = grow;
    a->text_max = text_max;
    jx_init(&a->j, article_cb, a);
}

void wa_locate(wa_article *a)
{
    const char *t = a->text;
    size_t byte = 0;
    uint32_t chars = 0;
    uint32_t last = 0;
    for (int k = 0; k < a->nsec; k++) {
        wa_sec *s = &a->sec[k];
        s->off = WA_NOOFF;
        if (s->chars == WA_NOOFF || !t) {
            continue;
        }
        if (s->chars < chars) {
            byte = 0;
            chars = 0;
        }
        while (byte < a->len && chars < s->chars) {
            byte++;
            while (byte < a->len && ((uint8_t)t[byte] & 0xc0) == 0x80) {
                byte++;
            }
            chars++;
        }
        if (byte >= a->len) {
            continue;
        }
        // To the start of its line, which should be a heading; else the
        // next heading close by.
        size_t p = byte;
        while (p && t[p - 1] != '\n') {
            p--;
        }
        if (t[p] != '=') {
            p = WA_NOOFF;
            for (size_t q = byte; q + 1 < a->len && q < byte + 2048; q++) {
                if (t[q] == '\n' && t[q + 1] == '=') {
                    p = q + 1;
                    break;
                }
            }
        }
        if (p != WA_NOOFF && p >= last) {
            s->off = (uint32_t)p;
            last = (uint32_t)p + 1;
        }
    }
}

bool wa_section_text(const wa_article *a, int k, const char **s, size_t *n)
{
    if (k < 0 || k > a->nsec || !a->text) {
        return false;
    }
    size_t start = 0;
    if (k > 0) {
        if (a->sec[k - 1].off == WA_NOOFF) {
            return false;
        }
        start = a->sec[k - 1].off;
    }
    size_t end = a->len;
    bool to_end = true;
    for (int i = k; i < a->nsec; i++) {
        if (a->sec[i].off != WA_NOOFF) {
            end = a->sec[i].off;
            to_end = false;
            break;
        }
    }
    if (to_end && a->cut && k > 0) {
        return false;
    }
    *s = a->text + start;
    *n = end > start ? end - start : 0;
    return true;
}

size_t wa_own_part(const char *s, size_t n)
{
    const char *nl = memchr(s, '\n', n);
    if (!nl) {
        return n;
    }
    for (size_t i = (size_t)(nl - s); i + 1 < n; i++) {
        if (s[i] == '\n' && s[i + 1] == '=') {
            return i + 1;
        }
    }
    return n;
}

static void langs_add(wa_query *q)
{
    size_t need = strlen(q->cl) + strlen(q->cn) + strlen(q->ct) + 3;
    if (!q->cl[0] || !q->ct[0] || q->langs_len + need + 1 > WA_LANGS_MAX) {
        return;
    }
    if (q->langs_len + need + 1 > q->langs_cap) {
        size_t cap = q->langs_cap ? q->langs_cap * 2 : 4096;
        while (cap < q->langs_len + need + 1) {
            cap *= 2;
        }
        char *nb = q->grow(q->langs, cap);
        if (!nb) {
            return;
        }
        q->langs = nb;
        q->langs_cap = cap;
    }
    q->langs_len += (size_t)snprintf(q->langs + q->langs_len, q->langs_cap - q->langs_len, "%s\t%s\t%s\n", q->cl,
                                     q->cn, q->ct);
    q->nlangs++;
}

static void query_cb(void *user, jx *j, jx_event ev, const char *v, size_t n)
{
    wa_query *q = user;
    if (ev == JX_STR || ev == JX_STR_PART) {
        if (jx_match(j, "query.pages.0.thumbnail.source")) {
            app(q->thumb, sizeof(q->thumb), v, n);
        } else if (jx_match(j, "query.pages.0.langlinks.*.lang")) {
            app(q->cl, sizeof(q->cl), v, n);
        } else if (jx_match(j, "query.pages.0.langlinks.*.langname")) {
            app(q->cn, sizeof(q->cn), v, n);
        } else if (jx_match(j, "query.pages.0.langlinks.*.title")) {
            app(q->ct, sizeof(q->ct), v, n);
        }
    } else if (ev == JX_TRUE && (jx_match(j, "query.pages.0.missing") || jx_match(j, "query.pages.0.invalid"))) {
        q->missing = true;
    } else if (ev == JX_ARR && jx_match(j, "query.pages.0.langlinks")) {
        q->has_langs = true;
    } else if (ev == JX_OBJ && jx_match(j, "query.pages.0.langlinks.*")) {
        q->cl[0] = q->cn[0] = q->ct[0] = 0;
    } else if (ev == JX_OBJ_END && jx_match(j, "query.pages.0.langlinks.*")) {
        // Names and titles with a tab or line end can't go in the list.
        if (!strpbrk(q->cn, "\t\n") && !strpbrk(q->ct, "\t\n") && wp_lang_valid(q->cl, strlen(q->cl))) {
            langs_add(q);
        }
    }
}

void wa_query_init(wa_query *q, wa_alloc grow)
{
    memset(q, 0, sizeof(*q));
    q->grow = grow;
    jx_init(&q->j, query_cb, q);
}

// --- Addresses ---

bool wa_section_url(const char *lang, const char *title, int k, char *out, size_t size)
{
    if (!wp_article_url(lang, title, strlen(title), out, size)) {
        return false;
    }
    if (k > 0) {
        size_t n = strlen(out);
        int w = snprintf(out + n, size - n, "?pollen_section=%d", k);
        return w > 0 && (size_t)w < size - n;
    }
    return true;
}

bool wa_full_url(const char *lang, const char *title, int k, char *out, size_t size)
{
    if (!wp_article_url(lang, title, strlen(title), out, size)) {
        return false;
    }
    size_t n = strlen(out);
    int w = snprintf(out + n, size - n, "?pollen_full=%d", k);
    return w > 0 && (size_t)w < size - n;
}

bool wa_langs_url(const char *lang, const char *title, char *out, size_t size)
{
    if (!wp_article_url(lang, title, strlen(title), out, size)) {
        return false;
    }
    size_t n = strlen(out);
    int w = snprintf(out + n, size - n, "?pollen_langs=1");
    return w > 0 && (size_t)w < size - n;
}

bool wa_save_url(const char *lang, const char *title, bool txt, char *out, size_t size)
{
    if (!wp_article_url(lang, title, strlen(title), out, size)) {
        return false;
    }
    size_t n = strlen(out);
    int w = snprintf(out + n, size - n, "?pollen_save=%s", txt ? "txt" : "pdb");
    return w > 0 && (size_t)w < size - n;
}

bool wa_wikimedia_host(const char *host)
{
    static const char *const sites[] = {
        "wikipedia.org", "wikimedia.org", "wiktionary.org", "wikidata.org", "wikibooks.org", "wikiquote.org",
        "wikisource.org", "wikinews.org", "wikiversity.org", "wikivoyage.org", "mediawiki.org",
        "wikimediafoundation.org", "wmfusercontent.org"};
    size_t hl = strlen(host);
    while (hl && host[hl - 1] == '.') {
        hl--;
    }
    for (size_t i = 0; i < sizeof(sites) / sizeof(sites[0]); i++) {
        size_t sl = strlen(sites[i]);
        if (hl == sl && !strncasecmp(host, sites[i], sl)) {
            return true;
        }
        if (hl > sl && host[hl - sl - 1] == '.' && !strncasecmp(host + hl - sl, sites[i], sl)) {
            return true;
        }
    }
    return false;
}

void wa_wait_text(int secs, char *out, size_t size)
{
    if (secs < 1) {
        secs = 1;
    }
    if (secs < 90) {
        snprintf(out, size, "%d second%s", secs, secs == 1 ? "" : "s");
    } else {
        int m = (secs + 59) / 60;
        snprintf(out, size, "%d minutes", m);
    }
}

// --- Pages ---

static void put_link(wp_buf *b, const wp_ctx *c, const char *abs, const char *text)
{
    wp_put_href(b, c, abs);
    wp_puts(b, text);
    wp_puts(b, "</a>");
}

// A section's line (HTML) as plain UTF-8.
static void line_plain(const char *s, char *out, size_t size)
{
    size_t o = 0;
    for (size_t i = 0; s[i] && o + 1 < size; i++) {
        if (s[i] == '<') {
            const char *e = strchr(s + i, '>');
            if (!e) {
                break;
            }
            i = (size_t)(e - s);
            continue;
        }
        if (s[i] == '&') {
            static const struct {
                const char *e;
                char c;
            } ents[] = {{"&amp;", '&'}, {"&lt;", '<'}, {"&gt;", '>'}, {"&quot;", '"'}, {"&#039;", '\''}};
            bool done = false;
            for (size_t k = 0; k < sizeof(ents) / sizeof(ents[0]) && !done; k++) {
                size_t el = strlen(ents[k].e);
                if (!strncmp(s + i, ents[k].e, el)) {
                    out[o++] = ents[k].c;
                    i += el - 1;
                    done = true;
                }
            }
            if (done) {
                continue;
            }
        }
        out[o++] = s[i];
    }
    out[o] = 0;
}

static void put_title(wp_buf *b, const char *title)
{
    wp_puts(b, "<h2>");
    wp_put_utf8(b, title, strlen(title));
    wp_puts(b, "</h2>\n");
    wp_to_1252(title, strlen(title), b->title, sizeof(b->title));
}

// Other languages and, for section k, its Full version.
static void put_tail(const wa_article *a, int k, const wp_ctx *c, wp_buf *b)
{
    char abs[URLX_MAX];
    wp_puts(b, "<p>");
    if (wa_langs_url(c->lang, a->title, abs, sizeof(abs))) {
        put_link(b, c, abs, "Other languages");
    }
    // The whole article as a file.
    if (wa_save_url(c->lang, a->title, false, abs, sizeof(abs))) {
        wp_puts(b, "<br>\nSave: ");
        put_link(b, c, abs, "Palm Doc");
        if (wa_save_url(c->lang, a->title, true, abs, sizeof(abs))) {
            wp_puts(b, " | ");
            put_link(b, c, abs, "Text");
        }
    }
    if (k >= 0 && wa_full_url(c->lang, a->title, k, abs, sizeof(abs))) {
        wp_puts(b, "<br>\n");
        put_link(b, c, abs, "Full version");
    }
    wp_puts(b, "</p>\n");
    wp_put_nav(b, c);
}

// The section before (d -1) or after (d 1) k that has text, or 0.
static int step(const wa_article *a, int k, int d)
{
    for (k += d; k >= 1 && k <= a->nsec; k += d) {
        if (!a->sec[k - 1].empty) {
            return k;
        }
    }
    return 0;
}

// Whether HTML from the converter shows any text outside its headings.
static bool has_text(const char *s, size_t n)
{
    bool head = false;
    for (size_t i = 0; i < n; i++) {
        char ch = s[i];
        if (ch == '<') {
            size_t e = i + 1;
            while (e < n && s[e] != '>') {
                e++;
            }
            bool close = i + 1 < n && s[i + 1] == '/';
            size_t nm = i + 1 + close;
            if (nm + 1 < n && (s[nm] == 'h' || s[nm] == 'H') && s[nm + 1] >= '1' && s[nm + 1] <= '6') {
                head = !close;
            }
            i = e;
        } else if (head || ch == ' ' || ch == '\n' || ch == '\t' || ch == '\r' || (uint8_t)ch == 0xa0) {
            continue;
        } else if (ch == '&' && n - i >= 6 && !memcmp(s + i, "&nbsp;", 6)) {
            i += 5;
        } else {
            return true;
        }
    }
    return false;
}

void wa_mark_empty(wa_article *a, const wp_ctx *c, wa_mem *m)
{
    wt_opts o = {.c = c, .captions = true};
    for (int k = 1; k <= a->nsec; k++) {
        wa_sec *x = &a->sec[k - 1];
        x->empty = x->hidden = false;
        const char *s;
        size_t n;
        if (!wa_section_text(a, k, &s, &n) || n > WA_EMPTY_MAX || m->wsize < wt_work_size(n)) {
            continue;
        }
        wp_buf b;
        wp_buf_init(&b, m->ib, m->ibsize);
        wt_convert(s, n, &o, m->work, m->wsize, &b, NULL);
        x->empty = !b.full && !has_text(b.buf, b.len);
    }
    // From the end, so each subsection is settled before its parent.
    for (int k = a->nsec; k >= 1; k--) {
        wa_sec *x = &a->sec[k - 1];
        if (!x->empty) {
            continue;
        }
        bool child = false;
        for (int j = k + 1; j <= a->nsec && a->sec[j - 1].toclevel > x->toclevel && !child; j++) {
            child = !a->sec[j - 1].hidden;
        }
        x->hidden = !child;
    }
}

// Converts s with the infobox (when ib is given) put in front of the text.
static void convert(const char *s, size_t n, const wp_ctx *c, bool captions, wa_mem *m, bool infobox, wp_buf *b)
{
    wt_opts o = {.c = c, .captions = captions};
    wp_buf ib;
    wp_buf_init(&ib, m->ib, infobox ? m->ibsize : 0);
    size_t mark = b->len;
    if (n > m->wsize / 3) {
        n = m->wsize / 3;
    }
    wt_convert(s, n, &o, m->work, m->wsize, b, infobox && m->ibsize > WP_RESERVE ? &ib : NULL);
    if (infobox && ib.len) {
        static const char pre[] = "<p>", post[] = "</p>\n";
        size_t add = ib.len + sizeof(pre) + sizeof(post) - 2;
        if (b->len + add + WP_RESERVE < b->size) {
            memmove(b->buf + mark + add, b->buf + mark, b->len - mark + 1);
            memcpy(b->buf + mark, pre, sizeof(pre) - 1);
            memcpy(b->buf + mark + sizeof(pre) - 1, ib.buf, ib.len);
            memcpy(b->buf + mark + sizeof(pre) - 1 + ib.len, post, sizeof(post) - 1);
            b->len += add;
        }
    }
}

void wa_first_page(const wa_article *a, const wp_ctx *c, const char *thumb, bool captions, wa_mem *m, wp_buf *b)
{
    put_title(b, a->title);
    if (thumb && *thumb) {
        char out[URLX_MAX * 3 + 16];
        if (urlx_rewrite(thumb, c->mode, out, sizeof(out))) {
            wp_puts(b, "<p><img src=\"");
            wp_put_esc(b, out, strlen(out));
            wp_puts(b, "\" alt=\"Picture\"></p>\n");
        }
    }
    const char *s;
    size_t n;
    if (wa_section_text(a, 0, &s, &n)) {
        convert(s, n, c, captions, m, true, b);
    }
    if (a->nsec) {
        wp_puts(b, "<h3>Contents</h3>\n<p>");
        char abs[URLX_MAX];
        for (int k = 1; k <= a->nsec; k++) {
            const wa_sec *x = &a->sec[k - 1];
            if (x->hidden) {
                continue;
            }
            for (int d = 1; d < x->toclevel && d < 6; d++) {
                wp_puts(b, "&nbsp;&nbsp;&nbsp;");
            }
            wp_put_esc(b, x->number, strlen(x->number));
            wp_puts(b, " ");
            if (!x->empty && wa_section_url(c->lang, a->title, k, abs, sizeof(abs))) {
                wp_put_href(b, c, abs);
                wp_put_html(b, x->line, strlen(x->line));
                wp_puts(b, "</a>");
            } else {
                wp_put_html(b, x->line, strlen(x->line));
            }
            wp_puts(b, "<br>\n");
        }
        wp_puts(b, "</p>\n");
    }
    put_tail(a, 0, c, b);
}

void wa_section_page(const wa_article *a, int k, const char *s, size_t n, const wp_ctx *c, bool captions,
                     wa_mem *m, wp_buf *b)
{
    char abs[URLX_MAX];
    wp_puts(b, "<p>");
    if (wa_section_url(c->lang, a->title, 0, abs, sizeof(abs))) {
        wp_put_href(b, c, abs);
        wp_put_utf8(b, a->title, strlen(a->title));
        wp_puts(b, "</a>");
    }
    wp_puts(b, "</p>\n");
    if (k >= 1 && k <= a->nsec) {
        char plain[WA_LINE_MAX], t[WP_TITLE_MAX + WA_LINE_MAX + 8];
        line_plain(a->sec[k - 1].line, plain, sizeof(plain));
        snprintf(t, sizeof(t), "%s: %s", a->title, plain);
        wp_to_1252(t, strlen(t), b->title, sizeof(b->title));
    }
    convert(s, n, c, captions, m, false, b);
    wp_puts(b, "<p>");
    int prev = step(a, k, -1), next = step(a, k, 1);
    if (prev && wa_section_url(c->lang, a->title, prev, abs, sizeof(abs))) {
        wp_put_href(b, c, abs);
        wp_puts(b, "&lt;&lt; ");
        wp_put_html(b, a->sec[prev - 1].line, strlen(a->sec[prev - 1].line));
        wp_puts(b, "</a><br>\n");
    }
    if (wa_section_url(c->lang, a->title, 0, abs, sizeof(abs))) {
        put_link(b, c, abs, "Contents");
    }
    if (next && wa_section_url(c->lang, a->title, next, abs, sizeof(abs))) {
        wp_puts(b, "<br>\n");
        wp_put_href(b, c, abs);
        wp_put_html(b, a->sec[next - 1].line, strlen(a->sec[next - 1].line));
        wp_puts(b, " &gt;&gt;</a>");
    }
    wp_puts(b, "</p>\n");
    put_tail(a, k, c, b);
}

// Whether UTF-8 text shows in Windows-1252 without '?' for what it can't.
static bool fits_1252(const char *s, size_t n)
{
    cs_dec d;
    cs_dec_init(&d, CS_UTF8);
    for (size_t i = 0; i < n; i++) {
        uint32_t cp[4];
        int k = cs_dec_byte(&d, (uint8_t)s[i], cp);
        for (int m = 0; m < k; m++) {
            char o[3];
            size_t ol = cs_to_1252(cp[m], o);
            if (cp[m] != '?' && ol == 1 && o[0] == '?') {
                return false;
            }
        }
    }
    return true;
}

void wa_langs_page(const char *title, const char *langs, size_t len, const wp_ctx *c, wp_buf *b)
{
    put_title(b, title);
    int shown = 0, other = 0;
    char abs[URLX_MAX];
    for (size_t i = 0; i < len;) {
        const char *e = memchr(langs + i, '\n', len - i);
        size_t ll = e ? (size_t)(e - langs - i) : len - i;
        const char *l = langs + i;
        i += ll + 1;
        const char *t1 = memchr(l, '\t', ll);
        const char *t2 = t1 ? memchr(t1 + 1, '\t', ll - (size_t)(t1 + 1 - l)) : NULL;
        if (!t2) {
            continue;
        }
        char code[WP_LANG_MAX + 1];
        size_t cl = (size_t)(t1 - l);
        const char *name = t1 + 1, *t = t2 + 1;
        size_t nl = (size_t)(t2 - name), tl = ll - (size_t)(t - l);
        if (!cl || cl > WP_LANG_MAX || !fits_1252(t, tl) || !fits_1252(name, nl)) {
            other++;
            continue;
        }
        memcpy(code, l, cl);
        code[cl] = 0;
        if (!shown) {
            wp_puts(b, "<p>");
        }
        shown++;
        if (wp_article_url(code, t, tl, abs, sizeof(abs))) {
            wp_put_href(b, c, abs);
            wp_put_utf8(b, t, tl);
            wp_puts(b, "</a>");
        } else {
            wp_put_utf8(b, t, tl);
        }
        wp_puts(b, " (");
        wp_put_utf8(b, nl ? name : code, nl ? nl : cl);
        wp_puts(b, ")<br>\n");
    }
    if (shown) {
        wp_puts(b, "</p>\n");
    } else {
        wp_puts(b, "<p>No other languages that this browser can show.</p>\n");
    }
    if (other) {
        char note[96];
        snprintf(note, sizeof(note), "<p>%d more in other scripts.</p>\n", other);
        wp_puts(b, note);
    }
    wp_puts(b, "<p>");
    if (wa_section_url(c->lang, title, 0, abs, sizeof(abs))) {
        put_link(b, c, abs, "Back to the article");
    }
    wp_puts(b, "</p>\n");
    wp_put_nav(b, c);
}

void wa_error_page(const char *title, const char *error, const char *info, const wp_ctx *c, wp_buf *b)
{
    put_title(b, title);
    if (!strcmp(error, "missingtitle")) {
        wp_puts(b, "<p>Wikipedia has no article with this title.</p>\n");
    } else if (!strcmp(error, "invalidtitle")) {
        wp_puts(b, "<p>That isn't a title Wikipedia can have.</p>\n");
    } else {
        wp_puts(b, "<p>Wikipedia couldn't give the article: ");
        wp_put_utf8(b, info && *info ? info : error, strlen(info && *info ? info : error));
        wp_puts(b, "</p>\n");
    }
    char q[WP_TITLE_MAX * 3], abs[URLX_MAX];
    if (urlx_qenc(title, strlen(title), q, sizeof(q)) &&
        snprintf(abs, sizeof(abs), "https://%s.wikipedia.org/w/index.php?search=%s&fulltext=1", c->lang, q) <
            (int)sizeof(abs)) {
        wp_puts(b, "<p>");
        put_link(b, c, abs, "Search for it");
        wp_puts(b, "</p>\n");
    }
    wp_put_nav(b, c);
}

// --- Full version ---

const char *const wa_drop_class[] = {"navbox",     "vertical-navbox", "sidebar",      "reflist",  "references",
                                     "reference",  "mw-editsection",  "ambox",        "metadata", "hatnote",
                                     "gallery",    "noprint",         "mw-empty-elt", "geo",      "coordinates",
                                     "infobox",    NULL};
const char *const wa_drop_id[] = {"coordinates", "toc", NULL};

static void full_out(void *user, const char *data, size_t n)
{
    wa_full *x = user;
    wp_put(x->b, data, n);
}

static void full_cb(void *user, jx *j, jx_event ev, const char *v, size_t n)
{
    wa_full *x = user;
    if (ev != JX_STR && ev != JX_STR_PART) {
        return;
    }
    if (jx_match(j, "parse.text")) {
        if (x->cut) {
            return;
        }
        hf_feed(x->f, (const uint8_t *)v, n);
        x->any = true;
        if (x->b->size - x->b->len < WA_FULL_SLACK) {
            x->cut = true;
            j->stop = true;
        }
    } else if (jx_match(j, "error.code")) {
        app(x->error, sizeof(x->error), v, n);
    } else if (jx_match(j, "error.info")) {
        app(x->info, sizeof(x->info), v, n);
    }
}

void wa_full_start(wa_full *x, hf *f, const wa_article *a, int k, const wp_ctx *c, bool pictures, int width,
                   wp_buf *b)
{
    memset(x, 0, sizeof(*x));
    x->f = f;
    x->b = b;
    char abs[URLX_MAX];
    wp_puts(b, "<p>");
    if (wa_section_url(c->lang, a->title, 0, abs, sizeof(abs))) {
        wp_put_href(b, c, abs);
        wp_put_utf8(b, a->title, strlen(a->title));
        wp_puts(b, "</a>");
    }
    wp_puts(b, "</p>\n");
    char t[WP_TITLE_MAX + WA_LINE_MAX + 16];
    if (k >= 1 && k <= a->nsec) {
        char plain[WA_LINE_MAX];
        line_plain(a->sec[k - 1].line, plain, sizeof(plain));
        snprintf(t, sizeof(t), "%s: %s (full)", a->title, plain);
    } else {
        snprintf(t, sizeof(t), "%s (full)", a->title);
    }
    wp_to_1252(t, strlen(t), b->title, sizeof(b->title));
    if (!wp_article_url(c->lang, a->title, strlen(a->title), x->url, sizeof(x->url))) {
        x->url[0] = 0;
    }
    hf_config cfg = {
        .mode = c->mode,
        .url = x->url,
        .charset = CS_UTF8,
        .out = full_out,
        .user = x,
        .pictures = pictures,
        .pic_width = width,
        .drop_class = wa_drop_class,
        .drop_id = wa_drop_id,
    };
    hf_init(f, &cfg);
    jx_init(&x->j, full_cb, x);
}

void wa_full_end(wa_full *x, const wa_article *a, int k, const wp_ctx *c)
{
    wp_buf *b = x->b;
    hf_finish(x->f);
    if (x->cut) {
        wp_puts(b, "<p>The rest of this section didn't fit.</p>\n");
    }
    char abs[URLX_MAX];
    wp_puts(b, "<p>");
    if (wa_section_url(c->lang, a->title, k >= 1 && k <= a->nsec ? k : 0, abs, sizeof(abs))) {
        put_link(b, c, abs, "Short version");
    }
    if (k >= 1 && wa_section_url(c->lang, a->title, 0, abs, sizeof(abs))) {
        wp_puts(b, "<br>\n");
        put_link(b, c, abs, "Contents");
    }
    wp_puts(b, "</p>\n");
    wp_put_nav(b, c);
}
