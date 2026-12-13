// SPDX-License-Identifier: GPL-3.0-or-later
// See pagesplit.h. The filter escapes '<' and '>' in text and attribute
// values, so every '<' starts a tag and the next '>' ends it.
#include "pagesplit.h"
#include <ctype.h>
#include <stdio.h>
#include <string.h>

static bool in_list(const char *name, const char *const *list, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        if (!strcmp(name, list[i])) {
            return true;
        }
    }
    return false;
}

static const char *const voids[] = {"br", "hr", "input", "img", "meta"};
// A split may follow these end tags (and br, hr).
static const char *const block_ends[] = {"p", "h1", "h2", "h3", "h4", "h5", "h6", "li", "ul", "ol", "dl", "dt",
                                         "dd", "blockquote", "pre", "table", "tr", "form"};
// Never split with these open.
static const char *const no_split[] = {"a", "select", "option", "textarea", "b", "i", "em", "strong", "code",
                                       "pre"};
// Splitting with these open works, but is best avoided.
static const char *const heavy[] = {"table", "form"};

#define N(a) (sizeof(a) / sizeof(a[0]))

// The tag starting at h[i] == '<': its name and whether it's an end tag.
// Returns the index after its '>', or 0 if there's none.
static size_t tag_at(const char *h, size_t len, size_t i, char name[12], bool *end)
{
    size_t j = i + 1;
    *end = j < len && h[j] == '/';
    if (*end) {
        j++;
    }
    size_t k = 0;
    while (j < len && isalnum((unsigned char)h[j])) {
        if (k < 11) {
            name[k++] = (char)tolower((unsigned char)h[j]);
        }
        j++;
    }
    name[k] = 0;
    const char *gt = memchr(h + j, '>', len - j);
    return gt ? (size_t)(gt - h) + 1 : 0;
}

static bool hidden_input(const char *h, size_t len, size_t i)
{
    static const char want[] = "<input type=\"hidden\"";
    return len - i >= sizeof(want) - 1 && !memcmp(h + i, want, sizeof(want) - 1);
}

// Applies the tag at h[i] to the stack. Returns the index after it
// (hidden fields after a form included), or 0 if it doesn't end.
static size_t apply(const char *h, size_t len, size_t i, ps_open *st, int *depth, char name[12], bool *end)
{
    size_t q = tag_at(h, len, i, name, end);
    if (!q || !*name) {
        return q;
    }
    if (*end) {
        for (int d = *depth - 1; d >= 0; d--) {
            if (!strcmp(st[d].name, name)) {
                *depth = d;
                break;
            }
        }
        return q;
    }
    if (in_list(name, voids, N(voids))) {
        return q;
    }
    size_t tag_end = q;
    if (!strcmp(name, "form")) {
        // Its hidden fields go with it when it's opened again.
        while (tag_end < len && hidden_input(h, len, tag_end)) {
            const char *gt = memchr(h + tag_end, '>', len - tag_end);
            if (!gt) {
                break;
            }
            tag_end = (size_t)(gt - h) + 1;
        }
    }
    if (*depth < PS_STACK) {
        ps_open *o = &st[(*depth)++];
        o->off = i;
        o->len = tag_end - i;
        snprintf(o->name, sizeof(o->name), "%s", name);
    }
    return tag_end;
}

static void walk(const char *h, size_t from, size_t to, ps_open *st, int *depth)
{
    size_t i = from;
    while (i < to) {
        const char *lt = memchr(h + i, '<', to - i);
        if (!lt) {
            return;
        }
        i = (size_t)(lt - h);
        char name[12];
        bool end;
        size_t q = apply(h, to, i, st, depth, name, &end);
        if (!q) {
            return;
        }
        i = q;
    }
}

void ps_init(ps_iter *it, const char *html, size_t len, size_t limit)
{
    memset(it, 0, sizeof(*it));
    it->html = html;
    it->len = len;
    it->limit = limit;
}

static size_t closing_len(const ps_open *st, int depth)
{
    size_t n = 0;
    for (int d = 0; d < depth; d++) {
        n += strlen(st[d].name) + 3;
    }
    return n;
}

static int stack_flags(const ps_open *st, int depth, bool *bad)
{
    int heavy_n = 0;
    *bad = false;
    for (int d = 0; d < depth; d++) {
        if (in_list(st[d].name, no_split, N(no_split))) {
            *bad = true;
        }
        if (in_list(st[d].name, heavy, N(heavy))) {
            heavy_n++;
        }
    }
    return heavy_n;
}

bool ps_next(ps_iter *it, ps_part *part)
{
    if (it->pos >= it->len) {
        return false;
    }
    const char *h = it->html;
    part->start = it->pos;
    // Tags open from the last part, opened again.
    part->pre_len = 0;
    for (int d = 0; d < it->depth; d++) {
        const ps_open *o = &it->stack[d];
        if (part->pre_len + o->len < PS_PRE_MAX) {
            memcpy(part->pre + part->pre_len, h + o->off, o->len);
            part->pre_len += o->len;
        }
    }
    part->pre[part->pre_len] = 0;

    size_t reserve = part->pre_len + PS_POST_MAX;
    size_t budget = it->limit > reserve + 256 ? it->limit - reserve : 256;
    size_t split;
    if (it->len - it->pos <= budget) {
        split = it->len;
    } else {
        ps_open st[PS_STACK];
        int depth = it->depth;
        memcpy(st, it->stack, sizeof(st[0]) * (size_t)depth);
        size_t stop = it->pos + budget;
        size_t clean = 0, ok = 0, any = 0;
        size_t i = it->pos;
        while (i < stop) {
            const char *lt = memchr(h + i, '<', stop - i);
            if (!lt) {
                break;
            }
            i = (size_t)(lt - h);
            char name[12];
            bool end;
            size_t q = apply(h, it->len, i, st, &depth, name, &end);
            if (!q || q > stop) {
                break;
            }
            i = q;
            bool bad;
            int heavy_n = stack_flags(st, depth, &bad);
            if (bad) {
                continue;
            }
            any = q;
            bool block = (end && in_list(name, block_ends, N(block_ends))) ||
                         (!end && (!strcmp(name, "br") || !strcmp(name, "hr")));
            if (block) {
                ok = q;
                if (!heavy_n) {
                    clean = q;
                }
            }
        }
        size_t half = it->pos + budget / 2;
        if (clean >= half) {
            split = clean;
        } else if (ok > it->pos) {
            split = ok;
        } else if (clean > it->pos) {
            split = clean;
        } else if (any > it->pos) {
            split = any;
        } else {
            // One long run of text: cut it, but not in a tag or an entity.
            split = stop;
            const char *lt = NULL;
            for (size_t k = it->pos; k < split; k++) {
                if (h[k] == '<') {
                    lt = h + k;
                } else if (h[k] == '>') {
                    lt = NULL;
                }
            }
            if (lt) {
                split = (size_t)(lt - h);
            }
            for (size_t k = split; k > it->pos && k + 10 > split; k--) {
                if (h[k - 1] == ';' || h[k - 1] == '>') {
                    break;
                }
                if (h[k - 1] == '&') {
                    split = k - 1;
                    break;
                }
            }
            if (split <= it->pos) {
                split = stop;
            }
        }
    }
    walk(h, it->pos, split, it->stack, &it->depth);
    part->end = split;
    part->post_len = 0;
    if (closing_len(it->stack, it->depth) < PS_POST_MAX) {
        for (int d = it->depth - 1; d >= 0; d--) {
            part->post_len += (size_t)snprintf(part->post + part->post_len, PS_POST_MAX - part->post_len, "</%s>",
                                               it->stack[d].name);
        }
    }
    part->post[part->post_len] = 0;
    it->pos = split;
    return true;
}

typedef struct {
    char *out;
    size_t size, len;
} pbuf;

static void add(pbuf *b, const char *s, size_t n)
{
    if (b->len + n >= b->size) {
        n = b->size - 1 - b->len;
    }
    memcpy(b->out + b->len, s, n);
    b->len += n;
    b->out[b->len] = 0;
}

static void adds(pbuf *b, const char *s)
{
    add(b, s, strlen(s));
}

size_t ps_page(char *out, size_t size, const char *title, const char *html, const ps_part *p, int n, int total,
               const char *link_base, bool go, int cut_kb)
{
    pbuf b = {out, size, 0};
    out[0] = 0;
    if (size < 2) {
        return 0;
    }
    adds(&b, "<html><head><title>");
    for (const char *t = title; *t; t++) {
        const char *esc = *t == '&' ? "&amp;" : *t == '<' ? "&lt;" : *t == '>' ? "&gt;" : NULL;
        if (esc) {
            adds(&b, esc);
        } else {
            add(&b, t, 1);
        }
    }
    if (!*title) {
        adds(&b, "Page");
    }
    adds(&b, "</title></head><body>");
    add(&b, p->pre, p->pre_len);
    add(&b, html + p->start, p->end - p->start);
    add(&b, p->post, p->post_len);
    if (cut_kb > 0 && n == total) {
        char note[64];
        if (cut_kb % 1024) {
            snprintf(note, sizeof(note), "<p>(Page cut short, it was over %d KB.)</p>", cut_kb);
        } else {
            snprintf(note, sizeof(note), "<p>(Page cut short, it was over %d MB.)</p>", cut_kb / 1024);
        }
        adds(&b, note);
    }
    if (total > 1 || go) {
        char line[600];
        adds(&b, "<hr><p>");
        if (total > 1) {
            if (n > 1) {
                snprintf(line, sizeof(line), "<a href=\"%s&amp;n=%d\">Previous</a> ", link_base, n - 1);
                adds(&b, line);
            }
            snprintf(line, sizeof(line), "Part %d of %d", n, total);
            adds(&b, line);
            if (n < total) {
                snprintf(line, sizeof(line), " <a href=\"%s&amp;n=%d\">Next</a>", link_base, n + 1);
                adds(&b, line);
            }
        }
        if (go) {
            adds(&b, total > 1 ? " | <a href=\"/go\">Address</a>" : "<a href=\"/go\">Address</a>");
        }
        adds(&b, "</p>");
    }
    adds(&b, "</body></html>");
    return b.len;
}
