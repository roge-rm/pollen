// SPDX-License-Identifier: GPL-3.0-or-later
// See htmlfilter.h.
#include "htmlfilter.h"
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include "picscale.h"

// --- Elements ---

enum {
    T_OTHER, T_A, T_P, T_BR, T_H1, T_H2, T_H3, T_H4, T_H5, T_H6, T_UL, T_OL, T_DL, T_LI, T_DT, T_DD,
    T_B, T_I, T_EM, T_STRONG, T_CODE, T_PRE, T_BLOCKQUOTE, T_HR, T_TABLE, T_TR, T_TD, T_TH, T_IMG,
    T_FORM, T_INPUT, T_SELECT, T_OPTION, T_TEXTAREA, T_BUTTON, T_TITLE, T_META, T_BASE, T_DIV, T_DROP,
};

#define F_KEEP 0x01     // goes out as itself
#define F_LAZY 0x02     // goes out only once something inside it does
#define F_BLOCK 0x04    // closes an open p, starts a line
#define F_VOID 0x08     // no end tag
#define F_BREAK 0x10    // a line break before and after
#define F_RAW 0x20      // raw text up to its end tag
#define F_RCDATA 0x40   // text with entities up to its end tag

static const struct {
    const char *name;
    uint8_t id, flags;
} tags[] = {
    {"a", T_A, F_KEEP | F_LAZY},
    {"p", T_P, F_KEEP | F_LAZY | F_BLOCK},
    {"br", T_BR, F_KEEP | F_VOID},
    {"h1", T_H1, F_KEEP | F_LAZY | F_BLOCK},
    {"h2", T_H2, F_KEEP | F_LAZY | F_BLOCK},
    {"h3", T_H3, F_KEEP | F_LAZY | F_BLOCK},
    {"h4", T_H4, F_KEEP | F_LAZY | F_BLOCK},
    {"h5", T_H5, F_KEEP | F_LAZY | F_BLOCK},
    {"h6", T_H6, F_KEEP | F_LAZY | F_BLOCK},
    {"ul", T_UL, F_KEEP | F_LAZY | F_BLOCK},
    {"ol", T_OL, F_KEEP | F_LAZY | F_BLOCK},
    {"dl", T_DL, F_KEEP | F_LAZY | F_BLOCK},
    {"li", T_LI, F_KEEP | F_LAZY | F_BLOCK},
    {"dt", T_DT, F_KEEP | F_LAZY | F_BLOCK},
    {"dd", T_DD, F_KEEP | F_LAZY | F_BLOCK},
    {"b", T_B, F_KEEP | F_LAZY},
    {"i", T_I, F_KEEP | F_LAZY},
    {"em", T_EM, F_KEEP | F_LAZY},
    {"strong", T_STRONG, F_KEEP | F_LAZY},
    {"code", T_CODE, F_KEEP | F_LAZY},
    {"pre", T_PRE, F_KEEP | F_BLOCK},
    {"blockquote", T_BLOCKQUOTE, F_KEEP | F_LAZY | F_BLOCK},
    {"hr", T_HR, F_KEEP | F_VOID | F_BLOCK},
    {"table", T_TABLE, F_KEEP | F_BLOCK},
    {"tr", T_TR, F_KEEP},
    {"td", T_TD, F_KEEP},
    {"th", T_TH, F_KEEP},
    {"img", T_IMG, F_VOID},
    {"form", T_FORM, F_KEEP | F_BLOCK},
    {"input", T_INPUT, F_VOID},
    {"select", T_SELECT, F_KEEP},
    {"option", T_OPTION, F_KEEP},
    {"textarea", T_TEXTAREA, F_KEEP | F_RCDATA},
    {"button", T_BUTTON, 0},
    {"title", T_TITLE, F_RCDATA},
    {"meta", T_META, F_VOID},
    {"base", T_BASE, F_VOID},
    {"link", T_OTHER, F_VOID},
    {"area", T_OTHER, F_VOID},
    {"col", T_OTHER, F_VOID},
    {"wbr", T_OTHER, F_VOID},
    {"source", T_OTHER, F_VOID},
    {"track", T_OTHER, F_VOID},
    {"param", T_OTHER, F_VOID},
    {"embed", T_OTHER, F_VOID},
    {"keygen", T_OTHER, F_VOID},
    {"script", T_DROP, F_RAW},
    {"style", T_DROP, F_RAW},
    {"iframe", T_DROP, F_RAW},
    {"noembed", T_DROP, F_RAW},
    {"noframes", T_DROP, F_RAW},
    {"xmp", T_DROP, F_RAW},
    {"svg", T_DROP, 0},
    {"math", T_DROP, 0},
    {"canvas", T_DROP, 0},
    {"video", T_DROP, 0},
    {"audio", T_DROP, 0},
    {"template", T_DROP, 0},
    {"object", T_DROP, 0},
    {"head", T_OTHER, 0},
    {"div", T_DIV, F_BREAK},
    {"section", T_DIV, F_BREAK},
    {"article", T_DIV, F_BREAK},
    {"header", T_DIV, F_BREAK},
    {"footer", T_DIV, F_BREAK},
    {"main", T_DIV, F_BREAK},
    {"nav", T_DIV, F_BREAK},
    {"aside", T_DIV, F_BREAK},
    {"figure", T_DIV, F_BREAK},
    {"figcaption", T_DIV, F_BREAK},
    {"address", T_DIV, F_BREAK},
    {"details", T_DIV, F_BREAK},
    {"summary", T_DIV, F_BREAK},
    {"center", T_DIV, F_BREAK},
    {"fieldset", T_DIV, F_BREAK},
    {"legend", T_DIV, F_BREAK},
    {"caption", T_DIV, F_BREAK},
    {"hgroup", T_DIV, F_BREAK},
    {"menu", T_DIV, F_BREAK},
    {"dialog", T_DIV, F_BREAK},
    {"search", T_DIV, F_BREAK},
};

#define NTAGS (sizeof(tags) / sizeof(tags[0]))

static int tag_index(const char *name)
{
    for (size_t i = 0; i < NTAGS; i++) {
        if (!strcmp(tags[i].name, name)) {
            return (int)i;
        }
    }
    return -1;
}

static const char *id_name(uint8_t id)
{
    for (size_t i = 0; i < NTAGS; i++) {
        if (tags[i].id == id && (tags[i].flags & F_KEEP)) {
            return tags[i].name;
        }
    }
    return "span";
}

static bool id_block(uint8_t id)
{
    for (size_t i = 0; i < NTAGS; i++) {
        if (tags[i].id == id) {
            return (tags[i].flags & F_BLOCK) || id == T_TR || id == T_TD || id == T_TH;
        }
    }
    return false;
}

// --- Entities ---

// 0xa0 to 0xff in order.
static const char *const latin1_names[96] = {
    "nbsp", "iexcl", "cent", "pound", "curren", "yen", "brvbar", "sect", "uml", "copy", "ordf", "laquo",
    "not", "shy", "reg", "macr", "deg", "plusmn", "sup2", "sup3", "acute", "micro", "para", "middot",
    "cedil", "sup1", "ordm", "raquo", "frac14", "frac12", "frac34", "iquest", "Agrave", "Aacute", "Acirc",
    "Atilde", "Auml", "Aring", "AElig", "Ccedil", "Egrave", "Eacute", "Ecirc", "Euml", "Igrave", "Iacute",
    "Icirc", "Iuml", "ETH", "Ntilde", "Ograve", "Oacute", "Ocirc", "Otilde", "Ouml", "times", "Oslash",
    "Ugrave", "Uacute", "Ucirc", "Uuml", "Yacute", "THORN", "szlig", "agrave", "aacute", "acirc", "atilde",
    "auml", "aring", "aelig", "ccedil", "egrave", "eacute", "ecirc", "euml", "igrave", "iacute", "icirc",
    "iuml", "eth", "ntilde", "ograve", "oacute", "ocirc", "otilde", "ouml", "divide", "oslash", "ugrave",
    "uacute", "ucirc", "uuml", "yacute", "thorn", "yuml",
};

static const struct {
    const char *name;
    uint32_t cp;
} more_names[] = {
    {"amp", '&'}, {"lt", '<'}, {"gt", '>'}, {"quot", '"'}, {"apos", '\''}, {"ndash", 0x2013},
    {"mdash", 0x2014}, {"lsquo", 0x2018}, {"rsquo", 0x2019}, {"sbquo", 0x201a}, {"ldquo", 0x201c},
    {"rdquo", 0x201d}, {"bdquo", 0x201e}, {"hellip", 0x2026}, {"bull", 0x2022}, {"trade", 0x2122},
    {"euro", 0x20ac}, {"dagger", 0x2020}, {"Dagger", 0x2021}, {"permil", 0x2030}, {"lsaquo", 0x2039},
    {"rsaquo", 0x203a}, {"OElig", 0x152}, {"oelig", 0x153}, {"Scaron", 0x160}, {"scaron", 0x161},
    {"Yuml", 0x178}, {"fnof", 0x192}, {"circ", 0x2c6}, {"tilde", 0x2dc}, {"ensp", 0x2002},
    {"emsp", 0x2003}, {"thinsp", 0x2009}, {"zwnj", 0x200c}, {"zwj", 0x200d}, {"lrm", 0x200e},
    {"rlm", 0x200f}, {"larr", 0x2190}, {"rarr", 0x2192}, {"harr", 0x2194}, {"minus", 0x2212},
    {"le", 0x2264}, {"ge", 0x2265}, {"ne", 0x2260}, {"infin", 0x221e}, {"asymp", 0x2248},
    {"prime", 0x2032}, {"Prime", 0x2033}, {"nbsp", 0xa0}, {"NewLine", '\n'}, {"Tab", '\t'},
};

// A named entity's code point, or 0.
static uint32_t entity_named(const char *name)
{
    for (size_t i = 0; i < sizeof(more_names) / sizeof(more_names[0]); i++) {
        if (!strcmp(more_names[i].name, name)) {
            return more_names[i].cp;
        }
    }
    for (int i = 0; i < 96; i++) {
        if (!strcmp(latin1_names[i], name)) {
            return 0xa0 + (uint32_t)i;
        }
    }
    return 0;
}

// The code point for "&...;" without the & and ;, or 0.
static uint32_t entity_value(const char *e)
{
    if (e[0] == '#') {
        unsigned long v;
        char *end;
        if (e[1] == 'x' || e[1] == 'X') {
            if (!isxdigit((unsigned char)e[2])) {
                return 0;
            }
            v = strtoul(e + 2, &end, 16);
        } else {
            if (!isdigit((unsigned char)e[1])) {
                return 0;
            }
            v = strtoul(e + 1, &end, 10);
        }
        if (*end) {
            return 0;
        }
        if (v == 0 || v > 0x10ffff || (v >= 0xd800 && v <= 0xdfff)) {
            return 0xfffd;
        }
        if (v >= 0x80 && v < 0xa0) {
            return cs_1252_to_cp((uint8_t)v);
        }
        return (uint32_t)v;
    }
    return entity_named(e);
}

// --- Output ---

static void emit(hf *f, const char *s, size_t n)
{
    if (n) {
        f->cfg.out(f->cfg.user, s, n);
        f->out_bytes += n;
        f->after_link = false;
    }
}

static void emits(hf *f, const char *s)
{
    emit(f, s, strlen(s));
}

// Windows-1252 bytes as page text.
static void emit_text(hf *f, const char *s, size_t n)
{
    size_t run = 0;
    for (size_t i = 0; i < n; i++) {
        const char *esc = s[i] == '&' ? "&amp;" : s[i] == '<' ? "&lt;" : s[i] == '>' ? "&gt;" : NULL;
        if (esc) {
            emit(f, s + run, i - run);
            emits(f, esc);
            run = i + 1;
        }
    }
    emit(f, s + run, n - run);
}

// Appends to a tag being built in f->ob.
static void ob_add(char *ob, size_t *o, const char *s)
{
    size_t n = strlen(s);
    if (*o + n < sizeof(((hf *)0)->ob)) {
        memcpy(ob + *o, s, n + 1);
        *o += n;
    }
}

// Appends an attribute value, escaped for double quotes.
static void ob_val(char *ob, size_t *o, const char *s)
{
    size_t cap = sizeof(((hf *)0)->ob);
    for (; *s; s++) {
        const char *esc = *s == '&' ? "&amp;" : *s == '<' ? "&lt;" : *s == '>' ? "&gt;" : *s == '"' ? "&quot;"
                                                                                                    : NULL;
        if (esc) {
            ob_add(ob, o, esc);
        } else if (*o + 1 < cap) {
            ob[(*o)++] = *s;
            ob[*o] = 0;
        }
    }
}

static void ob_attr(char *ob, size_t *o, const char *name, const char *val)
{
    ob_add(ob, o, " ");
    ob_add(ob, o, name);
    ob_add(ob, o, "=\"");
    ob_val(ob, o, val);
    ob_add(ob, o, "\"");
}

// Whatever is waiting: a line break, a space, then start tags held back.
static void flush(hf *f)
{
    if (f->brk && !f->line_start) {
        emits(f, "<br>");
        f->line_start = true;
        f->space = false;
    }
    f->brk = false;
    if (f->space && !f->line_start) {
        emit(f, " ", 1);
    }
    f->space = false;
    if (f->pend_len) {
        emit(f, f->pend, f->pend_len);
        f->pend_len = 0;
    }
    for (int i = f->depth - 1; i >= 0 && !f->stack[i].shown; i--) {
        f->stack[i].shown = true;
    }
}

// Something that isn't content (an anchor, a hidden field): out now, or
// with the start tags held back, so it stays in order.
static void emit_quiet(hf *f, const char *s)
{
    size_t n = strlen(s);
    if (f->pend_len && f->pend_len + n < HF_PEND_MAX) {
        memcpy(f->pend + f->pend_len, s, n);
        f->pend_len += n;
    } else {
        if (f->pend_len) {
            flush(f);
        }
        emit(f, s, n);
    }
}

static void push(hf *f, uint8_t id, const char *start, bool lazy)
{
    if (f->depth >= HF_STACK) {
        return;
    }
    size_t n = strlen(start);
    hf_elem *e = &f->stack[f->depth];
    e->id = id;
    if (lazy && f->pend_len + n < HF_PEND_MAX) {
        e->shown = false;
        e->pend = (uint16_t)f->pend_len;
        memcpy(f->pend + f->pend_len, start, n);
        f->pend_len += n;
    } else {
        flush(f);
        e->shown = true;
        emit(f, start, n);
    }
    f->depth++;
    if (id_block(id)) {
        f->line_start = true;
        f->space = false;
    }
}

static void pop(hf *f)
{
    hf_elem *e = &f->stack[--f->depth];
    if (!e->shown) {
        f->pend_len = e->pend;
        return;
    }
    char end[16];
    snprintf(end, sizeof(end), "</%s>", id_name(e->id));
    emits(f, end);
    // Links side by side (laid out apart by a stylesheet) get a space.
    f->after_link = e->id == T_A;
    if (id_block(e->id)) {
        f->line_start = true;
        f->space = false;
        f->brk = false;
    }
    if (e->id == T_PRE || e->id == T_TEXTAREA) {
        f->pre--;
    }
}

static bool is_boundary(uint8_t id)
{
    return id == T_TD || id == T_TH || id == T_TABLE || id == T_SELECT;
}

// Where id is open, looking down from the top as far as a table cell
// (or stop, if given). -1 if not open there.
static int find_open(const hf *f, uint8_t id, uint8_t stop)
{
    for (int i = f->depth - 1; i >= 0; i--) {
        uint8_t s = f->stack[i].id;
        if (s == id) {
            return i;
        }
        if (s == stop || (stop == 0 && is_boundary(s) && !is_boundary(id))) {
            return -1;
        }
    }
    return -1;
}

static void pop_to(hf *f, int i)
{
    while (f->depth > i) {
        pop(f);
    }
}

static void close_open(hf *f, uint8_t id, uint8_t stop)
{
    int i = find_open(f, id, stop);
    if (i >= 0) {
        pop_to(f, i);
    }
}

// Closes id if it's open above the nearest of two others (a list item
// above the nearest ul or ol).
static void close_open2(hf *f, uint8_t id, uint8_t stop1, uint8_t stop2)
{
    for (int i = f->depth - 1; i >= 0; i--) {
        uint8_t s = f->stack[i].id;
        if (s == id) {
            pop_to(f, i);
            return;
        }
        if (s == stop1 || s == stop2 || is_boundary(s)) {
            return;
        }
    }
}

static bool in_stack(const hf *f, uint8_t id)
{
    for (int i = 0; i < f->depth; i++) {
        if (f->stack[i].id == id) {
            return true;
        }
    }
    return false;
}

static void line_break(hf *f)
{
    if (!f->line_start) {
        f->brk = true;
    }
}

// --- Text ---

static void title_add(hf *f, uint32_t cp)
{
    char b[3];
    bool ws = cp == ' ' || cp == '\t' || cp == '\n' || cp == '\r' || cp == '\f' || cp == 0xa0;
    if (ws) {
        if (f->title_len && f->title[f->title_len - 1] != ' ' && f->title_len < HF_TITLE_MAX) {
            f->title[f->title_len++] = ' ';
        }
    } else {
        size_t n = cs_to_1252(cp, b);
        if (f->title_len + n <= HF_TITLE_MAX) {
            memcpy(f->title + f->title_len, b, n);
            f->title_len += n;
        }
    }
    f->title[f->title_len] = 0;
}

static void text_cp(hf *f, uint32_t cp)
{
    if (f->skip_depth) {
        return;
    }
    if (f->in_title) {
        title_add(f, cp);
        return;
    }
    bool ws = cp == ' ' || cp == '\t' || cp == '\n' || cp == '\r' || cp == '\f';
    if (f->in_button) {
        if (ws) {
            if (f->btn_len && f->btn_text[f->btn_len - 1] != ' ' && f->btn_len < sizeof(f->btn_text) - 1) {
                f->btn_text[f->btn_len++] = ' ';
            }
        } else {
            char b[3];
            size_t n = cs_to_1252(cp, b);
            if (f->btn_len + n < sizeof(f->btn_text)) {
                memcpy(f->btn_text + f->btn_len, b, n);
                f->btn_len += n;
            }
        }
        f->btn_text[f->btn_len] = 0;
        return;
    }
    // Inside a select only option text counts.
    if (f->depth && (f->stack[f->depth - 1].id == T_SELECT ||
                     f->stack[f->depth - 1].id == T_TABLE || f->stack[f->depth - 1].id == T_TR)) {
        return;
    }
    if (f->pre) {
        flush(f);
        char b[3];
        size_t n = cp == '\r' ? 0 : cp == '\t' || cp == '\n' ? (b[0] = (char)cp, 1) : cs_to_1252(cp, b);
        emit_text(f, b, n);
        f->line_start = cp == '\n';
        f->br_run = 0;
        return;
    }
    if (ws) {
        if (!f->line_start) {
            f->space = true;
        }
        return;
    }
    char b[3];
    size_t n = cs_to_1252(cp, b);
    if (!n) {
        return;
    }
    flush(f);
    emit_text(f, b, n);
    f->line_start = false;
    f->br_run = 0;
}

// --- Attributes ---

static const hf_attr *attr(const hf *f, const char *name)
{
    for (int i = 0; i < f->nattrs; i++) {
        if (!strcmp(f->attrs[i].name, name)) {
            return &f->attrs[i];
        }
    }
    return NULL;
}

// An attribute's value with entities and the page's charset decoded:
// UTF-8 for a URL, Windows-1252 otherwise. "" if absent.
static void attr_value(hf *f, const hf_attr *a, char *out, size_t size, bool url)
{
    size_t o = 0;
    out[0] = 0;
    if (!a || !a->value) {
        return;
    }
    const char *v = f->tag + a->off;
    size_t n = a->len;
    cs_dec_init(&f->adec, f->dec.kind);
    for (size_t i = 0; i < n;) {
        uint32_t cps[4];
        int k = 0;
        if (v[i] == '&') {
            // Up to 10 name characters, then ';'. Without the ';' a name
            // followed by '=' or a letter stays as typed (query strings).
            size_t j = i + 1;
            char e[12];
            size_t el = 0;
            while (j < n && el < 10 && (isalnum((unsigned char)v[j]) || (el == 0 && v[j] == '#'))) {
                e[el++] = v[j++];
            }
            e[el] = 0;
            uint32_t cp = el ? entity_value(e) : 0;
            if (cp && j < n && v[j] == ';') {
                cps[k++] = cp;
                i = j + 1;
            } else if (cp && e[0] != '#' && (j >= n || (v[j] != '=' && !isalnum((unsigned char)v[j])))) {
                cps[k++] = cp;
                i = j;
            } else if (cp && e[0] == '#') {
                cps[k++] = cp;
                i = j;
            } else {
                cps[k++] = '&';
                i++;
            }
        } else {
            k = cs_dec_byte(&f->adec, (uint8_t)v[i], cps);
            i++;
            if (i == n) {
                uint32_t more[4];
                int m = cs_dec_flush(&f->adec, more);
                for (int q = 0; q < m && k < 4; q++) {
                    cps[k++] = more[q];
                }
            }
        }
        for (int q = 0; q < k; q++) {
            char b[4];
            size_t bn = url ? cs_utf8(cps[q], b) : cs_to_1252(cps[q], b);
            if (o + bn >= size) {
                out[o] = 0;
                return;
            }
            memcpy(out + o, b, bn);
            o += bn;
        }
    }
    out[o] = 0;
}

// A link attribute resolved and rewritten into out. False to drop it.
static bool link_attr(hf *f, const hf_attr *a, char *out, size_t size)
{
    if (!a || !a->value) {
        return false;
    }
    attr_value(f, a, f->u1, sizeof(f->u1), true);
    const char *v = f->u1;
    while (*v == ' ' || *v == '\t' || *v == '\n' || *v == '\r') {
        v++;
    }
    if (!*v) {
        return false;
    }
    if (*v == '#') {
        return urlx_clean(v, strlen(v), out, size);
    }
    char abs[URLX_MAX];
    if (!urlx_resolve(f->base, v, abs, sizeof(abs))) {
        return false;
    }
    return urlx_rewrite(abs, f->cfg.mode, out, size);
}

// Whether the attribute's value, a space separated list, has a word from list.
static bool attr_word(const hf *f, const hf_attr *a, const char *const *list)
{
    if (!a || !a->value || !list) {
        return false;
    }
    const char *v = f->tag + a->off;
    size_t n = a->len;
    for (size_t i = 0; i < n;) {
        while (i < n && isspace((unsigned char)v[i])) {
            i++;
        }
        size_t s = i;
        while (i < n && !isspace((unsigned char)v[i])) {
            i++;
        }
        for (const char *const *w = list; i > s && *w; w++) {
            if (strlen(*w) == i - s && !memcmp(*w, v + s, i - s)) {
                return true;
            }
        }
    }
    return false;
}

static bool hidden(hf *f)
{
    if (attr(f, "hidden")) {
        return true;
    }
    if (attr_word(f, attr(f, "class"), f->cfg.drop_class) || attr_word(f, attr(f, "id"), f->cfg.drop_id)) {
        return true;
    }
    const hf_attr *s = attr(f, "style");
    if (!s || !s->value) {
        return false;
    }
    // "display:none" with any spacing.
    char st[256];
    size_t k = 0;
    for (size_t i = 0; i < s->len && k < sizeof(st) - 1; i++) {
        char c = (char)tolower((unsigned char)f->tag[s->off + i]);
        if (c != ' ' && c != '\t' && c != '\n') {
            st[k++] = c;
        }
    }
    st[k] = 0;
    return strstr(st, "display:none") != NULL;
}

// --- Elements ---

static void skip_start(hf *f, const char *name)
{
    snprintf(f->skip_name, sizeof(f->skip_name), "%s", name);
    f->skip_depth = 1;
}

static void anchor(hf *f, const hf_attr *a)
{
    if (!a || !a->value || !a->len) {
        return;
    }
    char name[128];
    attr_value(f, a, name, sizeof(name), false);
    size_t o = 0;
    char *ob = f->ob;
    ob[0] = 0;
    ob_add(ob, &o, "<a");
    ob_attr(ob, &o, "name", name);
    ob_add(ob, &o, "></a>");
    emit_quiet(f, ob);
}

static void start_link(hf *f)
{
    close_open(f, T_A, 0);
    const hf_attr *name = attr(f, "name");
    if (!link_attr(f, attr(f, "href"), f->u2, sizeof(f->u2)) || !strcmp(f->u2, "#")) {
        // No usable link: an anchor at most, and the text stays.
        anchor(f, name ? name : attr(f, "id"));
        return;
    }
    if (f->after_link) {
        f->space = true;
    }
    size_t o = 0;
    f->ob[0] = 0;
    ob_add(f->ob, &o, "<a");
    ob_attr(f->ob, &o, "href", f->u2);
    if (name && name->value && name->len) {
        char n[128];
        attr_value(f, name, n, sizeof(n), false);
        ob_attr(f->ob, &o, "name", n);
    }
    ob_add(f->ob, &o, ">");
    push(f, T_A, f->ob, true);
}

static int num_attr(hf *f, const char *name)
{
    const hf_attr *a = attr(f, name);
    if (!a || !a->value || !a->len) {
        return -1;
    }
    char v[12];
    size_t n = a->len < sizeof(v) - 1 ? a->len : sizeof(v) - 1;
    memcpy(v, f->tag + a->off, n);
    v[n] = 0;
    return isdigit((unsigned char)v[0]) ? atoi(v) : -1;
}

// A size in pixels: digits, maybe "px"; -1 for anything else, such as a
// percentage.
static int px_attr(hf *f, const char *name)
{
    const hf_attr *a = attr(f, name);
    if (!a || !a->value || !a->len || a->len > 8) {
        return -1;
    }
    const char *v = f->tag + a->off;
    int n = 0;
    size_t i = 0;
    while (i < a->len && isdigit((unsigned char)v[i])) {
        n = n * 10 + (v[i++] - '0');
    }
    if (!i || (i < a->len && (a->len - i != 2 || strncasecmp(v + i, "px", 2)))) {
        return -1;
    }
    return n;
}

// True if the address's path ends in a kind of picture Pollen can't
// convert.
static bool unconvertible(const char *url)
{
    static const char *const ext[] = {".webp", ".avif", ".svg", ".svgz", ".heic", ".jxl"};
    size_t n = strcspn(url, "?#");
    for (size_t i = 0; i < sizeof(ext) / sizeof(ext[0]); i++) {
        size_t el = strlen(ext[i]);
        if (n >= el && !strncasecmp(url + n - el, ext[i], el)) {
            return true;
        }
    }
    return false;
}

// With pictures on: an img through Pollen, or the alt text if it can't be
// shown. When linked, u1 holds the src as the page gave it and u2 as the
// PDA gets it.
static void picture(hf *f, bool linked, const char *text, bool decorative)
{
    if (!linked || unconvertible(f->u1)) {
        if (!decorative) {
            flush(f);
            emit(f, "[", 1);
            emit_text(f, text, strlen(text));
            emit(f, "]", 1);
            f->line_start = false;
            f->br_run = 0;
        }
        return;
    }
    flush(f);
    size_t o = 0;
    f->ob[0] = 0;
    ob_add(f->ob, &o, "<img");
    ob_attr(f->ob, &o, "src", f->u2);
    if (!decorative) {
        ob_attr(f->ob, &o, "alt", text);
    }
    int w = px_attr(f, "width"), h = px_attr(f, "height"), ow, oh;
    if (pic_fit(w, h, f->cfg.pic_width > 0 ? f->cfg.pic_width : 160, &ow, &oh)) {
        char n[48];
        snprintf(n, sizeof(n), " width=\"%d\" height=\"%d\"", ow, oh);
        ob_add(f->ob, &o, n);
    }
    ob_add(f->ob, &o, ">");
    emits(f, f->ob);
    f->line_start = false;
    f->br_run = 0;
}

static void image(hf *f)
{
    int w = num_attr(f, "width"), h = num_attr(f, "height");
    if ((w >= 0 && w <= 2) || (h >= 0 && h <= 2)) {
        return;
    }
    const hf_attr *alt = attr(f, "alt");
    char text[100];
    bool decorative = false;
    if (alt && alt->value) {
        attr_value(f, alt, text, sizeof(text), false);
        // Trimmed; nothing left means a picture for looks only.
        char *t = text;
        while (*t == ' ') {
            t++;
        }
        size_t n = strlen(t);
        while (n && t[n - 1] == ' ') {
            n--;
        }
        memmove(text, t, n);
        text[n] = 0;
        decorative = !n;
    } else if (alt) {
        text[0] = 0;
        decorative = true;
    } else {
        strcpy(text, "image");
    }
    if (decorative && !f->cfg.pictures) {
        return;
    }
    // Lazy-loading pages keep the real address in data-src.
    const hf_attr *src = attr(f, "src");
    if (!src || !src->value || !src->len || (src->len >= 5 && !strncasecmp(f->tag + src->off, "data:", 5))) {
        static const char *const others[] = {"data-src", "data-original", "data-lazy-src"};
        src = NULL;
        for (size_t i = 0; i < 3 && !src; i++) {
            src = attr(f, others[i]);
        }
    }
    bool linked = src && link_attr(f, src, f->u2, sizeof(f->u2));
    bool in_link = find_open(f, T_A, 0) >= 0;
    if (f->cfg.pictures) {
        picture(f, linked, text, decorative);
        return;
    }
    if (f->after_link && linked && !in_link) {
        f->space = true;
    }
    flush(f);
    if (linked && !in_link) {
        size_t o = 0;
        f->ob[0] = 0;
        ob_add(f->ob, &o, "<a");
        ob_attr(f->ob, &o, "href", f->u2);
        ob_add(f->ob, &o, ">");
        emits(f, f->ob);
    }
    emit(f, "[", 1);
    emit_text(f, text, strlen(text));
    emit(f, "]", 1);
    if (linked && !in_link) {
        emits(f, "</a>");
    }
    f->line_start = false;
    f->br_run = 0;
}

// Copies attributes from the source tag, decoded and escaped, if present.
static void copy_attrs(hf *f, char *ob, size_t *o, const char *const *names, size_t n)
{
    char v[256];
    for (size_t i = 0; i < n; i++) {
        const hf_attr *a = attr(f, names[i]);
        if (!a) {
            continue;
        }
        if (!a->value) {
            ob_add(ob, o, " ");
            ob_add(ob, o, names[i]);
            continue;
        }
        attr_value(f, a, v, sizeof(v), false);
        ob_attr(ob, o, names[i], v);
    }
}

static bool in_form(const hf *f)
{
    return in_stack(f, T_FORM);
}

static void input(hf *f)
{
    char type[16] = "text";
    const hf_attr *t = attr(f, "type");
    if (t) {
        attr_value(f, t, type, sizeof(type), false);
        for (char *c = type; *c; c++) {
            *c = (char)tolower((unsigned char)*c);
        }
    }
    static const char *const kept[] = {"text", "password", "checkbox", "radio", "submit", "hidden", "image"};
    bool known = false;
    for (size_t i = 0; i < sizeof(kept) / sizeof(kept[0]); i++) {
        known = known || !strcmp(type, kept[i]);
    }
    if (!strcmp(type, "button") || !strcmp(type, "reset") || !strcmp(type, "file")) {
        return;
    }
    if (!known) {
        // search, email, url, number and the rest are text to an old browser.
        strcpy(type, "text");
    }
    size_t o = 0;
    char *ob = f->ob;
    ob[0] = 0;
    ob_add(ob, &o, "<input");
    if (!strcmp(type, "image")) {
        // A picture button: a submit button with its alt text.
        char alt[64];
        attr_value(f, attr(f, "alt"), alt, sizeof(alt), false);
        ob_attr(ob, &o, "type", "submit");
        static const char *const names[] = {"name"};
        copy_attrs(f, ob, &o, names, 1);
        ob_attr(ob, &o, "value", *alt ? alt : "Go");
    } else {
        ob_attr(ob, &o, "type", type);
        static const char *const names[] = {"name", "value", "size", "checked"};
        copy_attrs(f, ob, &o, names, 4);
    }
    ob_add(ob, &o, ">");
    if (!strcmp(type, "hidden")) {
        emit_quiet(f, ob);
        return;
    }
    flush(f);
    emits(f, ob);
    f->line_start = false;
    f->br_run = 0;
}

static void button_end(hf *f)
{
    f->in_button = false;
    while (f->btn_len && f->btn_text[f->btn_len - 1] == ' ') {
        f->btn_text[--f->btn_len] = 0;
    }
    const char *label = *f->btn_text ? f->btn_text : *f->btn_value ? f->btn_value : "Go";
    size_t o = 0;
    char *ob = f->ob;
    ob[0] = 0;
    ob_add(ob, &o, "<input type=\"submit\"");
    if (*f->btn_name) {
        ob_attr(ob, &o, "name", f->btn_name);
        // A named button sends its value; the label has to be that.
        if (*f->btn_value) {
            label = f->btn_value;
        }
    }
    ob_attr(ob, &o, "value", label);
    ob_add(ob, &o, ">");
    flush(f);
    emits(f, ob);
    f->line_start = false;
}

static void form_start(hf *f)
{
    if (in_form(f) || f->form_ignored) {
        f->form_ignored++;
        return;
    }
    close_open(f, T_P, 0);
    char method[8] = "get";
    attr_value(f, attr(f, "method"), method, sizeof(method), false);
    bool post = !strcasecmp(method, "post");
    const hf_attr *act = attr(f, "action");
    char abs[URLX_MAX];
    bool ok;
    if (act && act->value && act->len) {
        attr_value(f, act, f->u1, sizeof(f->u1), true);
        ok = urlx_resolve(f->base, f->u1, abs, sizeof(abs));
    } else {
        ok = urlx_resolve(f->cfg.url, "", abs, sizeof(abs));
    }
    if (!ok) {
        // Somewhere we can't send it; the fields still show.
        f->form_ignored++;
        return;
    }
    // Pages in UTF-8 get their form data turned back from Windows-1252.
    bool utf8 = f->dec.kind != CS_1252;
    size_t o = 0;
    char *ob = f->ob;
    ob[0] = 0;
    ob_add(ob, &o, "<form");
    if (f->cfg.mode == URLX_GO && !post) {
        // A GET form replaces the action's query, so the target rides in
        // a hidden field.
        urlx_parts p;
        urlx_split(abs, &p);
        size_t n = p.query_len ? p.query_off : p.frag_len ? p.frag_off : strlen(abs);
        abs[n] = 0;
        ob_attr(ob, &o, "action", "/go");
        ob_add(ob, &o, "><input type=\"hidden\"");
        ob_attr(ob, &o, "name", "_u");
        ob_attr(ob, &o, "value", abs);
        ob_add(ob, &o, ">");
        if (utf8) {
            ob_add(ob, &o, "<input type=\"hidden\" name=\"_e\" value=\"u\">");
        }
    } else if (f->cfg.mode == URLX_GO) {
        urlx_parts p;
        urlx_split(abs, &p);
        if (p.frag_len) {
            abs[p.frag_off] = 0;
        }
        char *u = f->u2;
        size_t k = (size_t)snprintf(u, sizeof(f->u2), "/go?%su=", utf8 ? "e=u&" : "");
        if (!urlx_qenc(abs, strlen(abs), u + k, sizeof(f->u2) - k)) {
            f->form_ignored++;
            return;
        }
        ob_attr(ob, &o, "action", u);
        ob_add(ob, &o, " method=\"post\">");
    } else {
        if (!urlx_rewrite(abs, URLX_PROXY, f->u2, sizeof(f->u2))) {
            f->form_ignored++;
            return;
        }
        ob_attr(ob, &o, "action", f->u2);
        if (post) {
            ob_add(ob, &o, " method=\"post\"");
        }
        ob_add(ob, &o, ">");
    }
    f->space = false;
    f->brk = false;
    push(f, T_FORM, ob, false);
}

static void start_tag(hf *f, const char *name, bool self_close)
{
    int ti = tag_index(name);
    uint8_t id = ti >= 0 ? tags[ti].id : T_OTHER;
    uint8_t flags = ti >= 0 ? tags[ti].flags : 0;
    if (f->skip_depth) {
        if (!strcmp(name, f->skip_name) && !self_close && !(flags & F_VOID)) {
            f->skip_depth++;
        }
        return;
    }
    if (id == T_TITLE) {
        // Only the first; others (in svg, say) are dropped with their text.
        if (!f->title_done && !f->in_title) {
            f->in_title = true;
        } else if (!self_close) {
            skip_start(f, name);
        }
        return;
    }
    if (!(flags & F_VOID) && !self_close && (id == T_DROP || hidden(f))) {
        skip_start(f, name);
        return;
    }
    if (id == T_DROP || ((flags & F_VOID) && hidden(f))) {
        return;
    }
    // Inside a select only options count.
    if (in_stack(f, T_SELECT) && id != T_OPTION) {
        return;
    }
    if (f->in_button) {
        return;
    }
    // Fields outside a form can't be sent (pages use them with scripts).
    if ((id == T_INPUT || id == T_SELECT || id == T_TEXTAREA || id == T_BUTTON) && !in_form(f)) {
        if (!(flags & F_VOID) && !self_close) {
            skip_start(f, name);
        }
        return;
    }
    if (flags & F_BLOCK) {
        close_open(f, T_P, 0);
        f->space = false;
        f->brk = false;
    }
    switch (id) {
    case T_META: {
        char v[200];
        const hf_attr *cs = attr(f, "charset");
        if (cs && !f->charset_fixed) {
            attr_value(f, cs, v, sizeof(v), false);
            cs_kind k = cs_from_name(v, strlen(v));
            if (k != CS_AUTO) {
                cs_dec_init(&f->dec, k);
            }
        }
        char he[32];
        attr_value(f, attr(f, "http-equiv"), he, sizeof(he), false);
        attr_value(f, attr(f, "content"), v, sizeof(v), true);
        if (!strcasecmp(he, "content-type") && !f->charset_fixed) {
            char *p = strstr(v, "charset=");
            if (p) {
                cs_kind k = cs_from_name(p + 8, strcspn(p + 8, "; \"'"));
                if (k != CS_AUTO) {
                    cs_dec_init(&f->dec, k);
                }
            }
        } else if (!strcasecmp(he, "refresh")) {
            // "5; url=next": a link to it, since the browser won't go.
            char *p = strcasestr(v, "url=");
            if (p) {
                p += 4;
                while (*p == '\'' || *p == '"' || *p == ' ') {
                    p++;
                }
                size_t n = strcspn(p, "'\"");
                p[n] = 0;
                char abs[URLX_MAX];
                if (*p && urlx_resolve(f->base, p, abs, sizeof(abs)) &&
                    urlx_rewrite(abs, f->cfg.mode, f->u2, sizeof(f->u2))) {
                    size_t o = 0;
                    f->ob[0] = 0;
                    ob_add(f->ob, &o, "<p><a");
                    ob_attr(f->ob, &o, "href", f->u2);
                    ob_add(f->ob, &o, ">Continue</a></p>");
                    flush(f);
                    emits(f, f->ob);
                    f->line_start = true;
                }
            }
        }
        return;
    }
    case T_BASE: {
        const hf_attr *h = attr(f, "href");
        char abs[URLX_MAX];
        if (h && h->value) {
            attr_value(f, h, f->u1, sizeof(f->u1), true);
            if (urlx_resolve(f->cfg.url, f->u1, abs, sizeof(abs))) {
                strcpy(f->base, abs);
            }
        }
        return;
    }
    case T_DIV:
        line_break(f);
        return;
    case T_A:
        start_link(f);
        return;
    case T_IMG:
        image(f);
        return;
    case T_INPUT:
        input(f);
        return;
    case T_BUTTON: {
        char type[12] = "submit";
        attr_value(f, attr(f, "type"), type, sizeof(type), false);
        if (!*type) {
            strcpy(type, "submit");
        }
        if (strcasecmp(type, "submit") || !in_form(f)) {
            // Script buttons do nothing on an old browser.
            if (!self_close) {
                skip_start(f, name);
            }
            return;
        }
        f->in_button = true;
        f->btn_len = 0;
        f->btn_text[0] = 0;
        attr_value(f, attr(f, "name"), f->btn_name, sizeof(f->btn_name), false);
        attr_value(f, attr(f, "value"), f->btn_value, sizeof(f->btn_value), false);
        return;
    }
    case T_BR:
        if (f->br_run >= 2) {
            return;
        }
        flush(f);
        emits(f, "<br>");
        f->br_run++;
        f->line_start = true;
        f->space = false;
        return;
    case T_HR:
        flush(f);
        emits(f, "<hr>");
        f->line_start = true;
        return;
    case T_FORM:
        form_start(f);
        return;
    case T_SELECT: {
        size_t o = 0;
        f->ob[0] = 0;
        ob_add(f->ob, &o, "<select");
        static const char *const names[] = {"name", "size"};
        copy_attrs(f, f->ob, &o, names, 2);
        ob_add(f->ob, &o, ">");
        push(f, T_SELECT, f->ob, false);
        f->line_start = false;
        return;
    }
    case T_OPTION: {
        if (!in_stack(f, T_SELECT)) {
            return;
        }
        close_open(f, T_OPTION, T_SELECT);
        size_t o = 0;
        f->ob[0] = 0;
        ob_add(f->ob, &o, "<option");
        static const char *const names[] = {"value", "selected"};
        copy_attrs(f, f->ob, &o, names, 2);
        ob_add(f->ob, &o, ">");
        push(f, T_OPTION, f->ob, false);
        return;
    }
    case T_TEXTAREA: {
        size_t o = 0;
        f->ob[0] = 0;
        ob_add(f->ob, &o, "<textarea");
        static const char *const names[] = {"name"};
        copy_attrs(f, f->ob, &o, names, 1);
        ob_add(f->ob, &o, ">");
        push(f, T_TEXTAREA, f->ob, false);
        f->pre++;
        return;
    }
    case T_PRE:
        push(f, T_PRE, "<pre>", false);
        f->pre++;
        return;
    case T_TABLE:
        f->table_depth++;
        if (f->table_depth == 1) {
            push(f, T_TABLE, "<table>", false);
        } else {
            line_break(f);
        }
        return;
    case T_TR:
        if (f->table_depth != 1 || find_open(f, T_TABLE, T_TABLE) < 0) {
            line_break(f);
            return;
        }
        close_open(f, T_TR, T_TABLE);
        push(f, T_TR, "<tr>", false);
        return;
    case T_TD:
    case T_TH:
        if (f->table_depth != 1 || find_open(f, T_TABLE, T_TABLE) < 0) {
            line_break(f);
            return;
        }
        close_open2(f, T_TD, T_TR, T_TABLE);
        close_open2(f, T_TH, T_TR, T_TABLE);
        if (f->depth && f->stack[f->depth - 1].id == T_TABLE) {
            push(f, T_TR, "<tr>", false);
        }
        push(f, id, id == T_TD ? "<td>" : "<th>", false);
        return;
    case T_LI:
        close_open2(f, T_LI, T_UL, T_OL);
        push(f, T_LI, "<li>", true);
        return;
    case T_DT:
    case T_DD:
        close_open2(f, T_DT, T_DL, T_DL);
        close_open2(f, T_DD, T_DL, T_DL);
        push(f, id, id == T_DT ? "<dt>" : "<dd>", true);
        return;
    case T_H1:
    case T_H2:
    case T_H3:
    case T_H4:
    case T_H5:
    case T_H6: {
        for (uint8_t h = T_H1; h <= T_H6; h++) {
            close_open(f, h, 0);
        }
        anchor(f, attr(f, "id"));
        char t[8];
        snprintf(t, sizeof(t), "<%s>", name);
        push(f, id, t, true);
        return;
    }
    case T_P:
    case T_UL:
    case T_OL:
    case T_DL:
    case T_BLOCKQUOTE:
    case T_B:
    case T_I:
    case T_EM:
    case T_STRONG:
    case T_CODE: {
        char t[16];
        snprintf(t, sizeof(t), "<%s>", name);
        push(f, id, t, true);
        return;
    }
    default:
        return;
    }
}

static void end_tag(hf *f, const char *name)
{
    int ti = tag_index(name);
    uint8_t id = ti >= 0 ? tags[ti].id : T_OTHER;
    if (f->skip_depth) {
        if (!strcmp(name, f->skip_name)) {
            f->skip_depth--;
        }
        return;
    }
    if (id == T_TITLE) {
        if (f->in_title) {
            f->title_done = true;
            if (f->title_len && f->title[f->title_len - 1] == ' ') {
                f->title[--f->title_len] = 0;
            }
        }
        f->in_title = false;
        return;
    }
    if (f->in_button) {
        if (id == T_BUTTON) {
            button_end(f);
        }
        return;
    }
    if (in_stack(f, T_SELECT) && id != T_SELECT && id != T_OPTION) {
        return;
    }
    switch (id) {
    case T_DIV:
        line_break(f);
        return;
    case T_BR:
        start_tag(f, "br", true);
        return;
    case T_FORM:
        if (f->form_ignored) {
            f->form_ignored--;
            return;
        }
        close_open(f, T_FORM, T_TABLE);
        return;
    case T_TABLE:
        if (f->table_depth > 1) {
            f->table_depth--;
            line_break(f);
        } else if (f->table_depth == 1) {
            close_open(f, T_TABLE, 0xff);
            f->table_depth = 0;
        }
        return;
    case T_TR:
    case T_TD:
    case T_TH:
        if (f->table_depth != 1) {
            line_break(f);
            return;
        }
        close_open(f, id, T_TABLE);
        return;
    case T_P:
        if (find_open(f, T_P, 0) < 0) {
            line_break(f);
            return;
        }
        close_open(f, T_P, 0);
        return;
    case T_SELECT:
    case T_TEXTAREA:
    case T_OPTION:
    case T_PRE:
        close_open(f, id, 0xff);
        return;
    case T_A:
    case T_H1:
    case T_H2:
    case T_H3:
    case T_H4:
    case T_H5:
    case T_H6:
    case T_UL:
    case T_OL:
    case T_DL:
    case T_LI:
    case T_DT:
    case T_DD:
    case T_BLOCKQUOTE:
    case T_B:
    case T_I:
    case T_EM:
    case T_STRONG:
    case T_CODE:
        close_open(f, id, 0);
        return;
    default:
        return;
    }
}

// --- Tokenizer ---

enum { S_TEXT, S_ENT, S_LT, S_TAG, S_BANG, S_COMMENT, S_BOGUS, S_RAW };

static void dec_flush(hf *f)
{
    uint32_t cps[4];
    int n = cs_dec_flush(&f->dec, cps);
    for (int i = 0; i < n; i++) {
        text_cp(f, cps[i]);
    }
}

static void text_byte(hf *f, uint8_t b)
{
    uint32_t cps[4];
    int n = cs_dec_byte(&f->dec, b, cps);
    for (int i = 0; i < n; i++) {
        text_cp(f, cps[i]);
    }
}

// Splits the tag buffer into a name and attributes, then hands it on.
static void tag_done(hf *f)
{
    char *t = f->tag;
    size_t n = f->tag_len;
    bool end = n && t[0] == '/';
    size_t i = end ? 1 : 0;
    char name[16];
    size_t k = 0;
    bool long_name = false;
    while (i < n && !isspace((unsigned char)t[i]) && t[i] != '/') {
        if (k < sizeof(name) - 1) {
            name[k++] = (char)tolower((unsigned char)t[i]);
        } else {
            long_name = true;
        }
        i++;
    }
    name[k] = 0;
    if (!k) {
        return;
    }
    f->nattrs = 0;
    bool self_close = false;
    while (i < n) {
        while (i < n && (isspace((unsigned char)t[i]) || t[i] == '/')) {
            if (t[i] == '/') {
                self_close = true;
            }
            i++;
        }
        if (i >= n) {
            break;
        }
        self_close = false;
        size_t a = i;
        while (i < n && !isspace((unsigned char)t[i]) && t[i] != '=' && t[i] != '/') {
            i++;
        }
        size_t al = i - a;
        while (i < n && isspace((unsigned char)t[i])) {
            i++;
        }
        bool has_val = false;
        size_t vo = 0, vl = 0;
        bool cut = false;
        if (i < n && t[i] == '=') {
            i++;
            while (i < n && isspace((unsigned char)t[i])) {
                i++;
            }
            has_val = true;
            if (i < n && (t[i] == '"' || t[i] == '\'')) {
                char q = t[i++];
                vo = i;
                while (i < n && t[i] != q) {
                    i++;
                }
                vl = i - vo;
                cut = i >= n;
                if (i < n) {
                    i++;
                }
            } else {
                vo = i;
                while (i < n && !isspace((unsigned char)t[i])) {
                    i++;
                }
                vl = i - vo;
                cut = i >= n && f->tag_cut;
            }
        }
        if (cut && f->tag_cut) {
            break;
        }
        if (al && al < sizeof(f->attrs[0].name) && f->nattrs < HF_ATTRS) {
            hf_attr *at = &f->attrs[f->nattrs];
            bool dup = false;
            for (size_t c = 0; c < al; c++) {
                at->name[c] = (char)tolower((unsigned char)t[a + c]);
            }
            at->name[al] = 0;
            for (int d = 0; d < f->nattrs; d++) {
                dup = dup || !strcmp(f->attrs[d].name, at->name);
            }
            if (!dup) {
                at->off = (uint16_t)vo;
                at->len = (uint16_t)vl;
                at->value = has_val;
                f->nattrs++;
            }
        }
    }
    if (long_name) {
        name[0] = '-';
        name[1] = 0;
    }
    if (end) {
        end_tag(f, name);
        return;
    }
    start_tag(f, name, self_close);
    int ti = tag_index(name);
    if (ti >= 0 && (tags[ti].flags & (F_RAW | F_RCDATA)) && !self_close) {
        snprintf(f->raw_name, sizeof(f->raw_name), "%s", name);
        f->raw_text = (tags[ti].flags & F_RCDATA) != 0;
        f->raw_len = 0;
        f->state = S_RAW;
    }
}

static void tag_add(hf *f, char c)
{
    if (f->tag_len < HF_TAG_MAX - 1) {
        f->tag[f->tag_len++] = c;
    } else {
        f->tag_cut = true;
    }
}

static void tag_begin(hf *f, char c)
{
    f->tag_len = 0;
    f->tag_cut = false;
    f->tq = 0;
    f->after_eq = false;
    tag_add(f, c);
    f->state = S_TAG;
}

// An entity in text has ended at c (not taken). Emits it, or the text
// as it stood.
static void ent_done(hf *f, bool semicolon)
{
    f->ent[f->ent_len] = 0;
    uint32_t cp = f->ent_len ? entity_value(f->ent) : 0;
    if (cp) {
        text_cp(f, cp);
        return;
    }
    text_cp(f, '&');
    for (size_t i = 0; i < f->ent_len; i++) {
        text_cp(f, (uint8_t)f->ent[i]);
    }
    if (semicolon) {
        text_cp(f, ';');
    }
}

static void feed_byte(hf *f, uint8_t c)
{
    switch (f->state) {
    case S_TEXT:
        if (c == '<') {
            dec_flush(f);
            f->state = S_LT;
        } else if (c == '&') {
            dec_flush(f);
            f->ent_len = 0;
            f->ret_state = S_TEXT;
            f->state = S_ENT;
        } else {
            text_byte(f, c);
        }
        return;
    case S_ENT:
        if (c == ';') {
            ent_done(f, true);
            f->state = f->ret_state;
            return;
        }
        if (f->ent_len < 10 && (isalnum(c) || (c == '#' && f->ent_len == 0))) {
            f->ent[f->ent_len++] = (char)c;
            return;
        }
        ent_done(f, false);
        f->state = f->ret_state;
        feed_byte(f, c);
        return;
    case S_LT:
        if (isalpha(c)) {
            tag_begin(f, (char)c);
        } else if (c == '/') {
            tag_begin(f, '/');
        } else if (c == '!') {
            f->tag_len = 0;
            f->state = S_BANG;
        } else if (c == '?') {
            f->state = S_BOGUS;
        } else {
            text_cp(f, '<');
            f->state = S_TEXT;
            feed_byte(f, c);
        }
        return;
    case S_TAG:
        if (f->tag_len == 1 && f->tag[0] == '/' && !isalpha(c)) {
            // "</>" is nothing, "</ x" a bogus comment.
            f->state = c == '>' ? S_TEXT : S_BOGUS;
            return;
        }
        if (f->tq) {
            if (c == (uint8_t)f->tq) {
                f->tq = 0;
                f->after_eq = false;
            }
            tag_add(f, (char)c);
            return;
        }
        if (c == '>') {
            f->state = S_TEXT;
            tag_done(f);
            return;
        }
        if ((c == '"' || c == '\'') && f->after_eq) {
            f->tq = (char)c;
        } else if (c == '=') {
            f->after_eq = true;
        } else if (!isspace(c)) {
            f->after_eq = false;
        }
        tag_add(f, (char)c);
        return;
    case S_BANG:
        if (f->tag_len == 0 && c == '-') {
            f->tag_len = 1;
            return;
        }
        if (f->tag_len == 1) {
            f->state = c == '-' ? S_COMMENT : S_BOGUS;
            f->comment_len = 0;
            f->dash = 0;
            if (c == '>') {
                f->state = S_TEXT;
            }
            return;
        }
        f->state = c == '>' ? S_TEXT : S_BOGUS;
        return;
    case S_COMMENT:
        if (c == '>' && (f->dash >= 2 || (f->comment_len <= 1 && f->dash == f->comment_len))) {
            f->state = S_TEXT;
            return;
        }
        if (c == '-') {
            f->dash++;
        } else if (!(c == '!' && f->dash >= 2)) {
            f->dash = 0;
        }
        f->comment_len++;
        return;
    case S_BOGUS:
        if (c == '>') {
            f->state = S_TEXT;
        }
        return;
    case S_RAW: {
        size_t nl = strlen(f->raw_name);
        if (f->raw_len) {
            // Matching "</name".
            bool match;
            if (f->raw_len == 1) {
                match = c == '/';
            } else if (f->raw_len < nl + 2) {
                match = tolower(c) == (uint8_t)f->raw_name[f->raw_len - 2];
            } else {
                match = false;
                if (isspace(c) || c == '/' || c == '>') {
                    // The end tag: hand it to the tag states.
                    f->raw_len = 0;
                    dec_flush(f);
                    tag_begin(f, '/');
                    for (size_t i = 0; i < nl; i++) {
                        tag_add(f, f->raw_name[i]);
                    }
                    feed_byte(f, c);
                    return;
                }
            }
            if (match) {
                f->raw_buf[f->raw_len++] = (char)c;
                return;
            }
            size_t had = f->raw_len;
            f->raw_len = 0;
            if (f->raw_text) {
                for (size_t i = 0; i < had; i++) {
                    text_byte(f, (uint8_t)f->raw_buf[i]);
                }
            }
            feed_byte(f, c);
            return;
        }
        if (c == '<') {
            f->raw_buf[0] = '<';
            f->raw_len = 1;
            return;
        }
        if (f->raw_text) {
            if (c == '&') {
                dec_flush(f);
                f->ent_len = 0;
                f->ret_state = S_RAW;
                f->state = S_ENT;
                return;
            }
            text_byte(f, c);
        }
        return;
    }
    default:
        f->state = S_TEXT;
        return;
    }
}

// --- Interface ---

void hf_init(hf *f, const hf_config *cfg)
{
    memset(f, 0, sizeof(*f));
    f->cfg = *cfg;
    f->charset_fixed = cfg->charset != CS_AUTO;
    cs_dec_init(&f->dec, cfg->charset);
    snprintf(f->base, sizeof(f->base), "%s", cfg->url);
    f->line_start = true;
    f->state = S_TEXT;
}

void hf_feed(hf *f, const uint8_t *data, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        feed_byte(f, data[i]);
    }
}

void hf_finish(hf *f)
{
    if (f->state == S_ENT) {
        ent_done(f, false);
    }
    dec_flush(f);
    if (f->in_button) {
        button_end(f);
    }
    pop_to(f, 0);
    f->pend_len = 0;
}

const char *hf_title(const hf *f)
{
    return f->title;
}
