// SPDX-License-Identifier: GPL-3.0-or-later
// See wikitext.h. Three passes over a section, each into its own half of
// the scratch buffer except the last:
//   0. comments, references, nowiki, pre and math (source to A)
//   1. templates and file links (A to B)
//   2. blocks and inline markup (B to HTML)
// Between passes a byte that must stay text is written as ESC and the byte.
#include "wikitext.h"
#include <ctype.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include "charset.h"

#define ESC '\x01'

typedef struct {
    char *buf;
    size_t len, cap;
    bool full;
} obuf;

typedef struct {
    const wt_opts *o;
    obuf a, b;
    wp_buf *out;            // where HTML goes: the page, or ib for infobox lines
    wp_buf *ib;
    int ib_lines;
    bool ib_done;
    bool poem;              // pass 0 inside <poem>: line ends get <br>
    char q[4];              // open '' and ''' as 'i' and 'b', innermost last
    int nq;
    bool vis;               // text was written since the caller last cleared it
    bool comma;             // infobox values: <br> as ", "
    bool in_link;
    char list[16], item[16];
    int nlist;
    bool para;
} wt;

// --- Small helpers ---

static bool is_sp(char c)
{
    return c == ' ' || c == '\t' || c == '\r';
}

static void trim(const char **s, size_t *n)
{
    while (*n && (is_sp(**s) || **s == '\n')) {
        (*s)++;
        (*n)--;
    }
    while (*n && (is_sp((*s)[*n - 1]) || (*s)[*n - 1] == '\n')) {
        (*n)--;
    }
}

// s (n bytes) is w, case ignored; w in lower case.
static bool word_is(const char *s, size_t n, const char *w)
{
    return strlen(w) == n && !strncasecmp(s, w, n);
}

static bool in_list(const char *s, size_t n, const char *const *list)
{
    for (; *list; list++) {
        if (word_is(s, n, *list)) {
            return true;
        }
    }
    return false;
}

static const char *find(const char *s, size_t n, const char *w)
{
    size_t k = strlen(w);
    for (size_t i = 0; i + k <= n; i++) {
        if (!memcmp(s + i, w, k)) {
            return s + i;
        }
    }
    return NULL;
}

static void ob_put(obuf *o, const char *s, size_t n)
{
    if (o->full || n > o->cap - o->len) {
        o->full = true;
        return;
    }
    memmove(o->buf + o->len, s, n);
    o->len += n;
}

static void ob_s(obuf *o, const char *s)
{
    ob_put(o, s, strlen(s));
}

// Text that must not be read as markup later: ASCII punctuation and line
// ends get ESC in front. Other control bytes are dropped.
static void ob_lit(obuf *o, const char *s, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        uint8_t c = (uint8_t)s[i];
        if (c == '\t' || c == '\r') {
            ob_put(o, " ", 1);
        } else if (c < 0x20 && c != '\n') {
            continue;
        } else if (c < 0x80 && c != ' ' && !isalnum(c)) {
            char e[2] = {ESC, (char)c};
            ob_put(o, e, 2);
        } else {
            ob_put(o, s + i, 1);
        }
    }
}

// An HTML-like tag at s ('<'): its length, its name in lower case, and
// whether it is a closing tag or closes itself. 0 if it isn't a tag.
static size_t tag_at(const char *s, size_t n, char *name, size_t nsize, bool *close, bool *self)
{
    size_t i = 1, k = 0;
    *close = *self = false;
    if (i < n && s[i] == '/') {
        *close = true;
        i++;
    }
    while (i < n && isalnum((uint8_t)s[i])) {
        if (k + 1 < nsize) {
            name[k++] = (char)tolower((uint8_t)s[i]);
        }
        i++;
    }
    name[k] = 0;
    if (!k || !isalpha((uint8_t)name[0]) || i >= n) {
        return 0;
    }
    if (!(is_sp(s[i]) || s[i] == '\n' || s[i] == '/' || s[i] == '>')) {
        return 0;
    }
    char quote = 0, last = 0;
    for (; i < n && i < 1024; i++) {
        char c = s[i];
        if (quote) {
            if (c == quote) {
                quote = 0;
            }
            continue;
        }
        if ((c == '"' || c == '\'') && last == '=') {
            quote = c;
            continue;
        }
        if (c == '<') {
            return 0;
        }
        if (c == '>') {
            *self = s[i - 1] == '/';
            return i + 1;
        }
        if (!is_sp(c)) {
            last = c;
        }
    }
    return 0;
}

// Where "</name>" starts, case ignored, and its length; NULL if none.
static const char *find_close(const char *s, size_t n, const char *name, size_t *len)
{
    size_t nl = strlen(name);
    for (size_t i = 0; i + 3 + nl <= n; i++) {
        if (s[i] == '<' && s[i + 1] == '/' && !strncasecmp(s + i + 2, name, nl)) {
            size_t k = i + 2 + nl;
            while (k < n && is_sp(s[k])) {
                k++;
            }
            if (k < n && s[k] == '>') {
                *len = k + 1 - i;
                return s + i;
            }
        }
    }
    return NULL;
}

// --- Math ---

typedef struct {
    char *out;
    size_t size, len;
    bool ok;
} mbuf;

static void m_put(mbuf *m, const char *s)
{
    size_t n = strlen(s);
    if (m->len + n + 1 > m->size) {
        m->ok = false;
        return;
    }
    memcpy(m->out + m->len, s, n);
    m->len += n;
    m->out[m->len] = 0;
}

// The group after ^, _ or a command at s[*i]: {...}, \command or one
// character. False if there is none.
static bool m_group(const char *s, size_t n, size_t *i, const char **g, size_t *gn)
{
    while (*i < n && isspace((uint8_t)s[*i])) {
        (*i)++;
    }
    if (*i >= n) {
        return false;
    }
    size_t at = *i;
    if (s[at] == '{') {
        int d = 0;
        for (size_t k = at; k < n; k++) {
            if (s[k] == '{') {
                d++;
            } else if (s[k] == '}' && --d == 0) {
                *g = s + at + 1;
                *gn = k - at - 1;
                *i = k + 1;
                return true;
            }
        }
        return false;
    }
    if (s[at] == '\\') {
        size_t k = at + 1;
        while (k < n && isalpha((uint8_t)s[k])) {
            k++;
        }
        if (k == at + 1 && k < n) {
            k++;
        }
        *g = s + at;
        *gn = k - at;
        *i = k;
        return true;
    }
    *g = s + at;
    *gn = 1;
    *i = at + 1;
    return true;
}

static bool m_plain(const char *s, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        if (!isalnum((uint8_t)s[i]) && !strchr(" .,-+", s[i])) {
            return false;
        }
    }
    return n > 0;
}

bool wt_math(const char *s, size_t n, char *out, size_t size)
{
    static const struct {
        const char *cmd, *text;
    } cmds[] = {
        {"times", "\xc3\x97"}, {"pm", "\xc2\xb1"}, {"mu", "\xc2\xb5"}, {"cdot", "\xc2\xb7"},
        {"le", "<="}, {"leq", "<="}, {"ge", ">="}, {"geq", ">="}, {"ne", "!="}, {"neq", "!="},
        {"div", "\xc3\xb7"}, {"deg", "\xc2\xb0"}, {"ldots", "\xe2\x80\xa6"}, {"dots", "\xe2\x80\xa6"},
        {"cdots", "\xe2\x80\xa6"}, {"prime", "'"}, {"ast", "*"}, {"lt", "<"}, {"gt", ">"}, {"quad", " "},
        {"qquad", " "}, {"sin", "sin"}, {"cos", "cos"}, {"tan", "tan"}, {"log", "log"}, {"ln", "ln"},
        {"exp", "exp"}, {"min", "min"}, {"max", "max"}, {"gcd", "gcd"}, {"left", ""}, {"right", ""},
        {"big", ""}, {"Big", ""}, {"bigl", ""}, {"bigr", ""}, {"Bigl", ""}, {"Bigr", ""},
        {"displaystyle", ""}, {"textstyle", ""}, {"colon", ":"}, {"mid", "|"},
    };
    mbuf m = {out, size, 0, size > 0};
    if (size) {
        out[0] = 0;
    }
    bool space = false;
    size_t i = 0;
    while (i < n && m.ok) {
        char c = s[i];
        if (isspace((uint8_t)c) || c == '~') {
            space = true;
            i++;
            continue;
        }
        if (space && m.len) {
            m_put(&m, " ");
        }
        space = false;
        if (isalnum((uint8_t)c) || strchr("+-=()[],.<>|!/:;'*", c)) {
            char t[2] = {c, 0};
            m_put(&m, t);
            i++;
        } else if (c == '{' || c == '}') {
            i++;
        } else if (c == '^') {
            i++;
            const char *g;
            size_t gn;
            if (!m_group(s, n, &i, &g, &gn)) {
                return false;
            }
            while (gn && isspace((uint8_t)*g)) {
                g++;
                gn--;
            }
            while (gn && isspace((uint8_t)g[gn - 1])) {
                gn--;
            }
            if (word_is(g, gn, "2")) {
                m_put(&m, "\xc2\xb2");
            } else if (word_is(g, gn, "3")) {
                m_put(&m, "\xc2\xb3");
            } else if (word_is(g, gn, "1")) {
                m_put(&m, "\xc2\xb9");
            } else if (word_is(g, gn, "\\circ")) {
                m_put(&m, "\xc2\xb0");
            } else if (word_is(g, gn, "\\prime") || word_is(g, gn, "'")) {
                m_put(&m, "'");
            } else {
                return false;
            }
        } else if (c == '\\') {
            size_t k = i + 1;
            while (k < n && isalpha((uint8_t)s[k])) {
                k++;
            }
            if (k == i + 1) {
                // \, \; \{ and the like
                char x = i + 1 < n ? s[i + 1] : 0;
                i += 2;
                if (x == ',' || x == ';' || x == ':' || x == ' ') {
                    m_put(&m, " ");
                } else if (x == '!') {
                } else if (x && strchr("{}%$&#_", x)) {
                    char t[2] = {x, 0};
                    m_put(&m, t);
                } else {
                    return false;
                }
                continue;
            }
            const char *cmd = s + i + 1;
            size_t cl = k - i - 1;
            i = k;
            if (word_is(cmd, cl, "frac") || word_is(cmd, cl, "tfrac") || word_is(cmd, cl, "dfrac")) {
                const char *a, *b;
                size_t an, bn;
                if (!m_group(s, n, &i, &a, &an) || !m_group(s, n, &i, &b, &bn)) {
                    return false;
                }
                if (word_is(a, an, "1") && word_is(b, bn, "2")) {
                    m_put(&m, "\xc2\xbd");
                } else if (word_is(a, an, "1") && word_is(b, bn, "4")) {
                    m_put(&m, "\xc2\xbc");
                } else if (word_is(a, an, "3") && word_is(b, bn, "4")) {
                    m_put(&m, "\xc2\xbe");
                } else {
                    bool sa = true, sb = true;
                    for (size_t q = 0; q < an; q++) {
                        sa = sa && isalnum((uint8_t)a[q]);
                    }
                    for (size_t q = 0; q < bn; q++) {
                        sb = sb && isalnum((uint8_t)b[q]);
                    }
                    if (!an || !bn || !sa || !sb || an + bn + 2 > 32) {
                        return false;
                    }
                    char t[40];
                    snprintf(t, sizeof(t), "%.*s/%.*s", (int)an, a, (int)bn, b);
                    m_put(&m, t);
                }
                continue;
            }
            if (word_is(cmd, cl, "text") || word_is(cmd, cl, "mathrm") || word_is(cmd, cl, "textrm") ||
                word_is(cmd, cl, "mbox") || word_is(cmd, cl, "operatorname") || word_is(cmd, cl, "mathit") ||
                word_is(cmd, cl, "textit") || word_is(cmd, cl, "mathbf") || word_is(cmd, cl, "textbf") ||
                word_is(cmd, cl, "mathsf")) {
                const char *g;
                size_t gn;
                if (!m_group(s, n, &i, &g, &gn) || !m_plain(g, gn) || gn > 64) {
                    return false;
                }
                char t[72];
                snprintf(t, sizeof(t), "%.*s", (int)gn, g);
                m_put(&m, t);
                continue;
            }
            bool found = false;
            for (size_t q = 0; q < sizeof(cmds) / sizeof(cmds[0]); q++) {
                if (strlen(cmds[q].cmd) == cl && !memcmp(cmds[q].cmd, cmd, cl)) {
                    m_put(&m, cmds[q].text);
                    found = true;
                    break;
                }
            }
            if (!found) {
                return false;
            }
        } else {
            return false;
        }
    }
    while (m.len && m.out[m.len - 1] == ' ') {
        m.out[--m.len] = 0;
    }
    return m.ok && m.len > 0;
}

// --- Pass 0: comments, references, nowiki, pre, math ---

enum { K_OTHER, K_DROP, K_NOWIKI, K_PRE, K_MATH, K_CODE, K_TAGONLY, K_POEM };

static int tag_kind(const char *name)
{
    static const struct {
        const char *name;
        uint8_t kind;
    } kinds[] = {
        {"ref", K_DROP}, {"references", K_DROP}, {"gallery", K_DROP}, {"timeline", K_DROP},
        {"graph", K_DROP}, {"mapframe", K_DROP}, {"maplink", K_DROP}, {"templatestyles", K_DROP},
        {"imagemap", K_DROP}, {"score", K_DROP}, {"inputbox", K_DROP}, {"categorytree", K_DROP},
        {"templatedata", K_DROP}, {"includeonly", K_DROP}, {"indicator", K_DROP}, {"hiero", K_DROP},
        {"charinsert", K_DROP}, {"phonos", K_DROP}, {"nowiki", K_NOWIKI}, {"pre", K_PRE},
        {"syntaxhighlight", K_PRE}, {"source", K_PRE}, {"math", K_MATH}, {"chem", K_CODE}, {"ce", K_CODE},
        {"noinclude", K_TAGONLY}, {"onlyinclude", K_TAGONLY}, {"section", K_TAGONLY}, {"poem", K_POEM},
    };
    for (size_t i = 0; i < sizeof(kinds) / sizeof(kinds[0]); i++) {
        if (!strcmp(kinds[i].name, name)) {
            return kinds[i].kind;
        }
    }
    return K_OTHER;
}

// Source as code: whitespace runs as one space.
static void code(obuf *o, const char *s, size_t n)
{
    trim(&s, &n);
    ob_s(o, "<code>");
    for (size_t i = 0; i < n; i++) {
        if (isspace((uint8_t)s[i])) {
            while (i + 1 < n && isspace((uint8_t)s[i + 1])) {
                i++;
            }
            ob_put(o, " ", 1);
        } else {
            ob_lit(o, s + i, 1);
        }
    }
    ob_s(o, "</code>");
}

static void pass0(wt *t, const char *s, size_t n)
{
    obuf *o = &t->a;
    size_t i = 0;
    while (i < n && !o->full) {
        char c = s[i];
        if (c == '<' && n - i >= 4 && !memcmp(s + i, "<!--", 4)) {
            const char *e = find(s + i + 4, n - i - 4, "-->");
            i = e ? (size_t)(e - s) + 3 : n;
            continue;
        }
        if (c == '<') {
            char name[20];
            bool close, self;
            size_t tl = tag_at(s + i, n - i, name, sizeof(name), &close, &self);
            int kind = tl ? tag_kind(name) : K_OTHER;
            if (kind != K_OTHER && close) {
                // A stray closing tag of ours; the kept ones' close here too.
                i += tl;
                continue;
            }
            if (kind == K_TAGONLY) {
                i += tl;
                continue;
            }
            if (kind != K_OTHER) {
                size_t in = i + tl, end = in, after = in, cl = 0;
                if (!self) {
                    const char *e = find_close(s + in, n - in, name, &cl);
                    if (!e) {
                        // Not closed: only the tag goes.
                        i += tl;
                        continue;
                    }
                    end = (size_t)(e - s);
                    after = end + cl;
                }
                const char *body = s + in;
                size_t bn = end - in;
                const char *tag = s + i;
                if (kind == K_PRE && find(tag, tl, "inline")) {
                    kind = K_CODE;
                }
                if (kind == K_MATH && find(tag, tl, "chem")) {
                    kind = K_CODE;
                }
                switch (kind) {
                case K_NOWIKI:
                    ob_lit(o, body, bn);
                    break;
                case K_PRE:
                    while (bn && body[0] == '\n') {
                        body++;
                        bn--;
                    }
                    ob_s(o, "<pre>");
                    ob_lit(o, body, bn);
                    ob_s(o, "</pre>");
                    break;
                case K_MATH: {
                    // A formula of its own (display="block") on a line of its own.
                    bool block = find(tag, tl, "block") != NULL;
                    char m[512];
                    if (block) {
                        ob_s(o, "<br>");
                    }
                    if (bn < 400 && wt_math(body, bn, m, sizeof(m))) {
                        ob_lit(o, m, strlen(m));
                    } else {
                        code(o, body, bn);
                    }
                    if (block) {
                        ob_s(o, "<br>");
                    }
                    break;
                }
                case K_CODE:
                    code(o, body, bn);
                    break;
                case K_POEM: {
                    trim(&body, &bn);
                    bool was = t->poem;
                    t->poem = true;
                    pass0(t, body, bn);
                    t->poem = was;
                    break;
                }
                default:
                    break;
                }
                i = after;
                continue;
            }
        }
        if (c == '_' && i + 4 < n && s[i + 1] == '_' && isupper((uint8_t)s[i + 2])) {
            size_t k = i + 2;
            while (k < n && isupper((uint8_t)s[k])) {
                k++;
            }
            if (k + 1 < n && s[k] == '_' && s[k + 1] == '_') {
                i = k + 2;
                continue;
            }
        }
        if (c == '\n' && t->poem) {
            ob_s(o, "<br>\n");
            i++;
            continue;
        }
        if ((uint8_t)c < 0x20 && c != '\n' && c != '\t') {
            i++;
            continue;
        }
        ob_put(o, &c, 1);
        i++;
    }
}

// --- Pass 1: templates and file links ---

typedef struct {
    const char *s, *name;   // value; name for "name=value", else NULL
    size_t n, nn;
} targ;

// The next argument of a template's (or link's) inner text from *pos.
// The first is the template's name.
static bool next_arg(const char *s, size_t n, size_t *pos, targ *a)
{
    if (*pos > n) {
        return false;
    }
    size_t i = *pos, eq = 0;
    bool has_eq = false;
    int br = 0, sq = 0;
    for (; i < n; i++) {
        char c = s[i];
        if (c == ESC) {
            i++;
            continue;
        }
        if (c == '{' && i + 1 < n && s[i + 1] == '{') {
            br++;
            i++;
        } else if (c == '}' && i + 1 < n && s[i + 1] == '}' && br) {
            br--;
            i++;
        } else if (c == '[' && i + 1 < n && s[i + 1] == '[') {
            sq++;
            i++;
        } else if (c == ']' && i + 1 < n && s[i + 1] == ']' && sq) {
            sq--;
            i++;
        } else if (!br && !sq) {
            if (c == '|') {
                break;
            }
            if (c == '=' && !has_eq) {
                has_eq = true;
                eq = i;
            }
        }
    }
    if (i > n) {
        i = n;
    }
    a->name = NULL;
    a->nn = 0;
    if (has_eq) {
        a->name = s + *pos;
        a->nn = eq - *pos;
        trim(&a->name, &a->nn);
        a->s = s + eq + 1;
        a->n = i - eq - 1;
    } else {
        a->s = s + *pos;
        a->n = i - *pos;
    }
    trim(&a->s, &a->n);
    *pos = i + 1;
    return true;
}

// An argument name in a fixed form: lower case, spaces as '_'.
static void key_norm(const char *s, size_t n, char *out, size_t size)
{
    size_t o = 0;
    for (size_t i = 0; i < n && o + 1 < size; i++) {
        char c = s[i];
        out[o++] = c == ' ' ? '_' : (char)tolower((uint8_t)c);
    }
    out[o] = 0;
}

// Positional argument k (from 1), or one named "k".
static bool arg_pos(const char *s, size_t n, int k, const char **v, size_t *vn)
{
    size_t pos = 0;
    targ a;
    next_arg(s, n, &pos, &a);
    int at = 0;
    char num[8];
    snprintf(num, sizeof(num), "%d", k);
    while (next_arg(s, n, &pos, &a)) {
        if (a.name ? word_is(a.name, a.nn, num) : ++at == k) {
            *v = a.s;
            *vn = a.n;
            return true;
        }
    }
    return false;
}

static int arg_count(const char *s, size_t n)
{
    size_t pos = 0;
    targ a;
    next_arg(s, n, &pos, &a);
    int k = 0;
    while (next_arg(s, n, &pos, &a)) {
        k += !a.name;
    }
    return k;
}

static bool arg_named(const char *s, size_t n, const char *key, const char **v, size_t *vn)
{
    size_t pos = 0;
    targ a;
    next_arg(s, n, &pos, &a);
    while (next_arg(s, n, &pos, &a)) {
        char k[48];
        if (a.name && a.nn < sizeof(k)) {
            key_norm(a.name, a.nn, k, sizeof(k));
            if (!strcmp(k, key)) {
                *v = a.s;
                *vn = a.n;
                return true;
            }
        }
    }
    return false;
}

static bool arg_yes(const char *s, size_t n, const char *key)
{
    const char *v;
    size_t vn;
    return arg_named(s, n, key, &v, &vn) && vn && strchr("yYtT1", v[0]);
}

static void pass1(wt *t, const char *s, size_t n, int depth);
static void inl_lines(wt *t, const char *s, size_t n);

static void emit(wt *t, const char *s, size_t n, int depth)
{
    trim(&s, &n);
    pass1(t, s, n, depth + 1);
}

static bool emit_pos(wt *t, const char *s, size_t n, int k, int depth)
{
    const char *v;
    size_t vn;
    if (!arg_pos(s, n, k, &v, &vn)) {
        return false;
    }
    emit(t, v, vn, depth);
    return true;
}

// The lines written to B since m, as one line: "a, b, c", list marks off.
static void join_lines(wt *t, size_t m)
{
    obuf *o = &t->b;
    size_t e = o->len, n = e - m;
    if (o->full || n > o->cap - e) {
        return;
    }
    memcpy(o->buf + e, o->buf + m, n);
    const char *s = o->buf + e;
    o->len = m;
    bool first = true;
    size_t i = 0;
    while (i < n) {
        size_t k = i;
        while (k < n && s[k] != '\n') {
            k += s[k] == ESC ? 2 : 1;
        }
        if (k > n) {
            k = n;
        }
        const char *l = s + i;
        size_t ln = k - i;
        while (ln && (is_sp(*l) || strchr("*#:;", *l))) {
            l++;
            ln--;
        }
        trim(&l, &ln);
        if (ln) {
            if (!first) {
                ob_s(o, ", ");
            }
            ob_put(o, l, ln);
            first = false;
        }
        i = k + 1;
    }
}

static const char *const months[] = {"January", "February", "March",     "April",   "May",      "June",
                                     "July",    "August",   "September", "October", "November", "December"};

static long num_arg(const char *s, size_t n, int k)
{
    const char *v;
    size_t vn;
    if (!arg_pos(s, n, k, &v, &vn) || !vn) {
        return -1;
    }
    char tmp[16];
    snprintf(tmp, sizeof(tmp), "%.*s", (int)(vn < 15 ? vn : 15), v);
    char *end;
    long x = strtol(tmp, &end, 10);
    return end == tmp ? -1 : x;
}

// A date from positional arguments first (year), first + 1 (month) and
// first + 2 (day): "August 4, 1961", or "4 August 1961" with df=y.
static void date(wt *t, const char *s, size_t n, int first)
{
    long y = num_arg(s, n, first), m = num_arg(s, n, first + 1), d = num_arg(s, n, first + 2);
    char out[48];
    if (y < 0) {
        return;
    }
    if (m >= 1 && m <= 12 && d >= 1 && d <= 31) {
        if (arg_yes(s, n, "df")) {
            snprintf(out, sizeof(out), "%ld %s %ld", d, months[m - 1], y);
        } else {
            snprintf(out, sizeof(out), "%s %ld, %ld", months[m - 1], d, y);
        }
    } else if (m >= 1 && m <= 12) {
        snprintf(out, sizeof(out), "%s %ld", months[m - 1], y);
    } else {
        snprintf(out, sizeof(out), "%ld", y);
    }
    ob_lit(&t->b, out, strlen(out));
}

static void unit(wt *t, const char *u, size_t un)
{
    static const struct {
        const char *code, *text;
    } units[] = {
        {"km2", "km\xc2\xb2"},  {"m2", "m\xc2\xb2"},     {"cm2", "cm\xc2\xb2"},   {"sqkm", "km\xc2\xb2"},
        {"sqmi", "sq mi"},      {"mi2", "sq mi"},        {"sqft", "sq ft"},       {"ft2", "sq ft"},
        {"m3", "m\xc2\xb3"},    {"km3", "km\xc2\xb3"},   {"C", "\xc2\xb0" "C"},   {"F", "\xc2\xb0" "F"},
        {"kph", "km/h"},        {"acre", "acres"},       {"USgal", "US gal"},     {"impgal", "imp gal"},
        {"LT", "long tons"},    {"ST", "short tons"},    {"cuft", "cu ft"},       {"ft3", "cu ft"},
    };
    trim(&u, &un);
    obuf *o = &t->b;
    if (un > 2 && u[0] == 'e' && (u[1] == '3' || u[1] == '6' || u[1] == '9')) {
        ob_s(o, u[1] == '3' ? "thousand " : u[1] == '6' ? "million " : "billion ");
        u += 2;
        un -= 2;
    }
    for (size_t i = 0; i < sizeof(units) / sizeof(units[0]); i++) {
        if (strlen(units[i].code) == un && !memcmp(units[i].code, u, un)) {
            ob_lit(o, units[i].text, strlen(units[i].text));
            return;
        }
    }
    ob_lit(o, u, un);
}

// {{convert|1|km|...}}: "1 km"; a range "1|to|2|km": "1 to 2 km".
static void convert(wt *t, const char *s, size_t n, int depth)
{
    const char *v, *sep, *u;
    size_t vn, sn, un;
    if (!arg_pos(s, n, 1, &v, &vn)) {
        return;
    }
    emit(t, v, vn, depth);
    int k = 2;
    if (arg_pos(s, n, 2, &sep, &sn)) {
        static const char *const words[] = {"to", "and", "or", "by", "x", "+/-", "-", "\xe2\x80\x93", "&ndash;", NULL};
        if (in_list(sep, sn, words)) {
            if (word_is(sep, sn, "-") || word_is(sep, sn, "\xe2\x80\x93") || word_is(sep, sn, "&ndash;")) {
                ob_s(&t->b, "\xe2\x80\x93");
            } else if (word_is(sep, sn, "x") || word_is(sep, sn, "by")) {
                ob_s(&t->b, " \xc3\x97 ");
            } else if (word_is(sep, sn, "+/-")) {
                ob_s(&t->b, " \xc2\xb1 ");
            } else {
                ob_s(&t->b, " ");
                ob_put(&t->b, sep, sn);
                ob_s(&t->b, " ");
            }
            emit_pos(t, s, n, 3, depth);
            k = 4;
        }
    }
    if (arg_pos(s, n, k, &u, &un) && un) {
        ob_s(&t->b, " ");
        unit(t, u, un);
    }
}

// {{Official website|URL}}, {{URL|URL|label}}, {{Plain link|URL|label}}:
// a link with its label, else "Official website" or the address's host.
// Without an address (Wikidata's) it is dropped.
static void link_tmpl(wt *t, const char *s, size_t n, const char *nm, int depth)
{
    const char *u, *l;
    size_t un, ln;
    if (!arg_pos(s, n, 1, &u, &un) && !arg_named(s, n, "url", &u, &un)) {
        return;
    }
    trim(&u, &un);
    for (size_t i = 0; i < un; i++) {
        if (is_sp(u[i]) || u[i] == '\n' || u[i] == '[' || u[i] == ']' || u[i] == ESC) {
            return;
        }
    }
    if (!un) {
        return;
    }
    if (!arg_pos(s, n, 2, &l, &ln) && !arg_named(s, n, "name", &l, &ln)) {
        ln = 0;
    }
    if (ln) {
        trim(&l, &ln);
    }
    obuf *o = &t->b;
    ob_s(o, "[");
    bool scheme = find(u, un, "://") || (un > 2 && u[0] == '/' && u[1] == '/');
    if (!scheme) {
        ob_s(o, "https://");
    }
    ob_put(o, u, un);
    ob_s(o, " ");
    if (ln) {
        emit(t, l, ln, depth);
    } else if (!strncmp(nm, "official", 8)) {
        ob_s(o, "Official website");
    } else {
        const char *h = u;
        size_t hn = un;
        const char *sl = find(u, un, "//");
        if (sl) {
            hn -= (size_t)(sl + 2 - u);
            h = sl + 2;
        }
        size_t e = 0;
        while (e < hn && h[e] != '/' && h[e] != '?' && h[e] != '#') {
            e++;
        }
        ob_lit(o, h, e);
    }
    ob_s(o, "]");
}

// {{Percentage|part|whole|decimals}}: "52.5%".
static void percentage(wt *t, const char *s, size_t n)
{
    long a = num_arg(s, n, 1), b = num_arg(s, n, 2), d = num_arg(s, n, 3);
    if (a < 0 || b <= 0) {
        return;
    }
    d = d < 0 ? 0 : d > 3 ? 3 : d;
    long long scale = 1;
    for (long i = 0; i < d; i++) {
        scale *= 10;
    }
    long long v = ((long long)a * 200 * scale + b) / (2LL * b);
    char out[48];
    if (d) {
        snprintf(out, sizeof(out), "%lld.%0*lld%%", v / scale, (int)d, v % scale);
    } else {
        snprintf(out, sizeof(out), "%lld%%", v);
    }
    ob_lit(&t->b, out, strlen(out));
}

// {{formatnum:1234567}}: "1,234,567". Anything but a plain number is
// left out.
static void formatnum(wt *t, const char *v, size_t vn)
{
    trim(&v, &vn);
    size_t i = vn && v[0] == '-' ? 1 : 0, d = i;
    while (d < vn && isdigit((uint8_t)v[d])) {
        d++;
    }
    if (d == i || d - i > 18) {
        return;
    }
    for (size_t k = d; k < vn; k++) {
        if (!isdigit((uint8_t)v[k]) && !(k == d && v[k] == '.')) {
            return;
        }
    }
    char out[48];
    size_t o = 0;
    if (i) {
        out[o++] = '-';
    }
    for (size_t k = i; k < d; k++) {
        if (k > i && (d - k) % 3 == 0) {
            out[o++] = ',';
        }
        out[o++] = v[k];
    }
    for (size_t k = d; k < vn && o + 1 < sizeof(out); k++) {
        out[o++] = v[k];
    }
    ob_lit(&t->b, out, o);
}

static void ib_render(wt *t, size_t m);

// One "Label: value" line into the infobox. label is plain text, or
// wikitext with label_wt.
static void ib_line(wt *t, const char *label, size_t ln, bool label_wt, const char *v, size_t vn, int depth)
{
    trim(&v, &vn);
    if (!vn || t->ib_lines >= WT_INFOBOX_LINES) {
        return;
    }
    wp_buf *ib = t->ib;
    size_t mark = ib->len, bm = t->b.len;
    bool bfull = t->b.full;
    wp_buf *save = t->out;
    t->out = ib;
    t->comma = true;
    wp_puts(ib, "<b>");
    if (label_wt) {
        pass1(t, label, ln, depth + 1);
        ib_render(t, bm);
        t->b.len = bm;
    } else {
        wp_put_utf8(ib, label, ln);
    }
    wp_puts(ib, "</b>: ");
    t->vis = false;
    pass1(t, v, vn, depth + 1);
    ib_render(t, bm);
    t->b.len = bm;
    t->b.full = bfull;
    if (!t->vis || ib->full) {
        ib->len = mark;
        ib->buf[mark] = 0;
        ib->full = false;
    } else {
        wp_puts(ib, "<br>\n");
        t->ib_lines++;
    }
    t->comma = false;
    t->out = save;
}

static bool ib_skip(const char *k)
{
    static const char *const exact[] = {"name", "title", "common_name", "conventional_long_name", "alt", "above",
                                        "subheader", "module", "embed", "child", "website", "symbol",
                                        "symbol_type", NULL};
    static const char *const part[] = {"image", "map", "caption", "logo", "flag", "coat", "seal", "signature",
                                       "pushpin", "coor", "width", "size", "upright", "style", "class",
                                       "footnote", "_ref", "_note", "_alt", "header", "module", NULL};
    static const char *const end[] = {"_year", "_rank", "_link", "ref", "refs", "notes", NULL};
    if (in_list(k, strlen(k), exact)) {
        return true;
    }
    for (int i = 0; part[i]; i++) {
        if (strstr(k, part[i])) {
            return true;
        }
    }
    size_t kl = strlen(k);
    for (int i = 0; end[i]; i++) {
        size_t el = strlen(end[i]);
        if (kl >= el && !strcmp(k + kl - el, end[i])) {
            return true;
        }
    }
    return false;
}

// Value and label argument names that go together: data1 and label1,
// leader_name1 and leader_title1 and the like.
static const char *const ib_pairs[][2] = {
    {"data", "label"}, {"_name", "_title"}, {"_date", "_event"}, {"_info", "_name"}};

static bool ib_partner(const char *s, size_t n, const char *k, const char **v, size_t *vn)
{
    for (size_t i = 0; i < sizeof(ib_pairs) / sizeof(ib_pairs[0]); i++) {
        const char *at = strstr(k, ib_pairs[i][0]);
        if (!at) {
            continue;
        }
        char other[64];
        snprintf(other, sizeof(other), "%.*s%s%s", (int)(at - k), k, ib_pairs[i][1], at + strlen(ib_pairs[i][0]));
        if (arg_named(s, n, other, v, vn)) {
            return true;
        }
    }
    return false;
}

// A label argument whose value argument is there: shown with it.
static bool ib_is_label(const char *s, size_t n, const char *k)
{
    for (size_t i = 0; i < sizeof(ib_pairs) / sizeof(ib_pairs[0]); i++) {
        const char *at = strstr(k, ib_pairs[i][1]);
        if (!at) {
            continue;
        }
        char other[64];
        const char *v;
        size_t vn;
        snprintf(other, sizeof(other), "%.*s%s%s", (int)(at - k), k, ib_pairs[i][0], at + strlen(ib_pairs[i][1]));
        if (arg_named(s, n, other, &v, &vn)) {
            return true;
        }
    }
    return false;
}

static void infobox(wt *t, const char *s, size_t n, int depth)
{
    if (!t->ib || t->ib_done) {
        return;
    }
    t->ib_done = true;
    size_t pos = 0;
    targ a;
    next_arg(s, n, &pos, &a);
    while (t->ib_lines < WT_INFOBOX_LINES && next_arg(s, n, &pos, &a)) {
        char k[48];
        if (!a.name || !a.n || a.nn >= sizeof(k)) {
            continue;
        }
        key_norm(a.name, a.nn, k, sizeof(k));
        if (ib_skip(k) || ib_is_label(s, n, k)) {
            continue;
        }
        const char *lv;
        size_t ln;
        if (ib_partner(s, n, k, &lv, &ln) && ln) {
            ib_line(t, lv, ln, true, a.s, a.n, depth);
            continue;
        }
        // "leader_name1" as "Leader name"; "area_km2" stays "Area km2".
        static const char *const units[] = {"km", "mi", "m", "ft", "sq", NULL};
        char label[48];
        size_t l = 0;
        for (size_t i = 0; k[i] && l + 1 < sizeof(label); i++) {
            label[l++] = k[i] == '_' ? ' ' : k[i];
        }
        size_t d = l;
        while (d && isdigit((uint8_t)label[d - 1])) {
            d--;
        }
        if (d < l && d >= 2 && isalpha((uint8_t)label[d - 1])) {
            size_t w = d;
            while (w && label[w - 1] != ' ') {
                w--;
            }
            if (!in_list(label + w, d - w, units)) {
                l = d;
            }
        }
        while (l > 1 && label[l - 1] == ' ') {
            l--;
        }
        label[l] = 0;
        label[0] = (char)toupper((uint8_t)label[0]);
        ib_line(t, label, l, false, a.s, a.n, depth);
    }
}

static void tmpl(wt *t, const char *s, size_t n, int depth)
{
    if (depth >= WT_DEPTH) {
        return;
    }
    size_t pos = 0;
    targ a;
    next_arg(s, n, &pos, &a);
    // The name: lower case, '_' as ' ', one space at most, no "Template:".
    char nm[48];
    size_t k = 0;
    const char *p = a.s;
    size_t pn = a.n;
    if (a.name) {
        p = s;
        pn = 0;
        while (pn < n && s[pn] != '|') {
            pn++;
        }
        trim(&p, &pn);
    }
    for (size_t i = 0; i < pn && k + 1 < sizeof(nm); i++) {
        char c = p[i] == '_' ? ' ' : (char)tolower((uint8_t)p[i]);
        if (c == ' ' && (!k || nm[k - 1] == ' ')) {
            continue;
        }
        nm[k++] = c;
    }
    nm[k] = 0;
    if (!strncmp(nm, "template:", 9)) {
        memmove(nm, nm + 9, strlen(nm + 9) + 1);
        k = strlen(nm);
    }
    obuf *o = &t->b;
    static const struct {
        const char *name, *text;
        bool lit;
    } texts[] = {
        {"nbsp", "\xc2\xa0", false},          {"spaces", "\xc2\xa0", false},
        {"snd", " \xe2\x80\x93 ", false},     {"spaced ndash", " \xe2\x80\x93 ", false},
        {"spaced en dash", " \xe2\x80\x93 ", false}, {"ndash", "\xe2\x80\x93", false},
        {"en dash", "\xe2\x80\x93", false},   {"mdash", "\xe2\x80\x94", false},
        {"em dash", "\xe2\x80\x94", false},   {"'", "'", true},
        {"!", "|", false},                    {"!!", "||", false},
        {"=", "=", true},                     {"dot", " \xc2\xb7 ", false},
        {"middot", "\xc2\xb7", false},        {"\xc2\xb7", " \xc2\xb7 ", false},
        {"pipe", "|", true},                  {"colon", ":", true},
    };
    for (size_t i = 0; i < sizeof(texts) / sizeof(texts[0]); i++) {
        if (!strcmp(nm, texts[i].name)) {
            if (texts[i].lit) {
                ob_lit(o, texts[i].text, strlen(texts[i].text));
            } else {
                ob_s(o, texts[i].text);
            }
            return;
        }
    }
    if (!strncmp(nm, "infobox", 7) || !strcmp(nm, "taxobox") || !strcmp(nm, "speciesbox") ||
        !strcmp(nm, "automatic taxobox")) {
        infobox(t, s, n, depth);
        return;
    }
    static const char *const first[] = {"nowrap", "nobr", "small", "smaller", "big", "larger", "nobold",
                                        "noitalic", "abbr", "abbrlink", "math", "smallcaps", "sc", "serif",
                                        "sub", "ipa", "angbr", "bracket", "keypress", "code", "center", "centre",
                                        "not a typo", "proper name", NULL};
    static const char *const second[] = {"lang", "langx", "transl", "transliteration", "resize", "native phrase",
                                         "native name", NULL};
    static const char *const ital[] = {"mvar", "var", "varserif", NULL};
    static const char *const dates[] = {"birth date", "death date", "start date", "end date",
                                        "birth date and age", "death date and age", "start date and age",
                                        "end date and age", "film date", "release date", NULL};
    static const char *const lists[] = {"flatlist", "plainlist", "hlist", "ubl", "unbulleted list",
                                        "bulleted list", "startflatlist", "plain list", "flat list", NULL};
    static const char *const links[] = {"official website", "official site", "official", "url", "plain link",
                                        "plainlink", NULL};
    if (!strcmp(nm, "ipa") && arg_count(s, n) >= 2) {
        emit_pos(t, s, n, 2, depth);
    } else if (in_list(nm, k, first) || (!strncmp(nm, "ipa-", 4) && k > 4)) {
        emit_pos(t, s, n, 1, depth);
    } else if (!strncmp(nm, "lang-", 5) && k > 5) {
        emit_pos(t, s, n, 1, depth);
    } else if (in_list(nm, k, second)) {
        if (!emit_pos(t, s, n, 2, depth)) {
            emit_pos(t, s, n, 1, depth);
        }
    } else if (in_list(nm, k, ital)) {
        ob_s(o, "''");
        emit_pos(t, s, n, 1, depth);
        ob_s(o, "''");
    } else if (!strcmp(nm, "sup")) {
        const char *v;
        size_t vn;
        if (arg_pos(s, n, 1, &v, &vn)) {
            if (word_is(v, vn, "2")) {
                ob_s(o, "\xc2\xb2");
            } else if (word_is(v, vn, "3")) {
                ob_s(o, "\xc2\xb3");
            } else if (word_is(v, vn, "1")) {
                ob_s(o, "\xc2\xb9");
            } else {
                ob_lit(o, "^", 1);
                emit(t, v, vn, depth);
            }
        }
    } else if (in_list(nm, k, dates)) {
        date(t, s, n, 1);
    } else if (!strcmp(nm, "convert") || !strcmp(nm, "cvt")) {
        convert(t, s, n, depth);
    } else if (!strcmp(nm, "as of")) {
        ob_s(o, arg_yes(s, n, "lc") ? "as of " : "As of ");
        date(t, s, n, 1);
    } else if (!strcmp(nm, "circa") || !strcmp(nm, "c.")) {
        ob_s(o, "c. ");
        emit_pos(t, s, n, 1, depth);
    } else if (!strcmp(nm, "sic")) {
        for (int i = 1; i <= 3; i++) {
            emit_pos(t, s, n, i, depth);
        }
        if (!arg_yes(s, n, "hide")) {
            ob_lit(o, " [sic]", 6);
        }
    } else if (in_list(nm, k, lists)) {
        size_t m = o->len;
        for (int i = 1; i <= 64; i++) {
            size_t before = o->len;
            if (i > 1) {
                ob_s(o, "\n");
            }
            if (!emit_pos(t, s, n, i, depth)) {
                o->len = before;
                break;
            }
        }
        join_lines(t, m);
    } else if (in_list(nm, k, links)) {
        link_tmpl(t, s, n, nm, depth);
    } else if (!strcmp(nm, "percentage")) {
        percentage(t, s, n);
    } else if (!strncmp(nm, "formatnum:", 10)) {
        formatnum(t, nm + 10, k - 10);
    } else if (!strcmp(nm, "us$") || !strcmp(nm, "ca$") || !strcmp(nm, "a$")) {
        ob_lit(o, nm[0] == 'u' ? "US$" : nm[0] == 'c' ? "CA$" : "A$", nm[0] == 'a' ? 2 : 3);
        emit_pos(t, s, n, 1, depth);
    } else if (!strcmp(nm, "gloss")) {
        ob_lit(o, "'", 1);
        emit_pos(t, s, n, 1, depth);
        ob_lit(o, "'", 1);
    }
    // Every other template is dropped with its contents.
}

static const char *const file_ns[] = {"file", "image", "media", "datei", "bild", "fichier", "archivo", "imagen",
                                      "immagine", "bestand", "afbeelding", "arquivo", "ficheiro", "imagem", "fil",
                                      "tiedosto", "kuva", "fitxer", "imatge", "plik", "soubor", NULL};
static const char *const cat_ns[] = {"category", "kategorie", "kategori", "luokka", "categorie", "categoria",
                                     "categor\xc3\xad" "a", "cat\xc3\xa9" "gorie", "kategoria", NULL};

// The namespace before ':' in a link's target: true if it is in list.
static bool link_ns(const char *s, size_t n, const char *const *list)
{
    while (n && is_sp(*s)) {
        s++;
        n--;
    }
    const char *c = memchr(s, ':', n < 24 ? n : 24);
    if (!c) {
        return false;
    }
    size_t pn = (size_t)(c - s);
    while (pn && is_sp(s[pn - 1])) {
        pn--;
    }
    return in_list(s, pn, list);
}

// Where the [[ at s[i] is closed, past its "]]", or 0.
static size_t match_links(const char *s, size_t n, size_t i)
{
    int d = 0;
    for (size_t k = i; k + 1 < n; k++) {
        if (s[k] == ESC) {
            k++;
        } else if (s[k] == '[' && s[k + 1] == '[') {
            d++;
            k++;
        } else if (s[k] == ']' && s[k + 1] == ']') {
            if (--d == 0) {
                return k + 2;
            }
            k++;
        }
    }
    return 0;
}

static size_t match_braces(const char *s, size_t n, size_t i)
{
    int d = 0;
    for (size_t k = i; k + 1 < n; k++) {
        if (s[k] == ESC) {
            k++;
        } else if (s[k] == '{' && s[k + 1] == '{') {
            d++;
            k++;
        } else if (s[k] == '}' && s[k + 1] == '}') {
            if (--d == 0) {
                return k + 2;
            }
            k++;
        }
    }
    return 0;
}

// [[File:...]]: with captions on, a thumbnail on a line of its own leaves
// its caption as a paragraph.
static void file(wt *t, const char *s, size_t n, bool alone, int depth)
{
    if (!t->o->captions || !alone) {
        return;
    }
    static const char *const opts[] = {"thumb", "thumbnail", "frame", "framed", "frameless", "border", "left",
                                       "right", "center", "centre", "none", "upright", "baseline", "middle",
                                       "sub", "super", "top", "text-top", "bottom", "text-bottom", NULL};
    static const char *const named[] = {"alt", "link", "upright", "page", "class", "lang", "thumbtime", "start",
                                        "end", "thumb", "thumbnail", "border", NULL};
    size_t pos = 0;
    targ a;
    next_arg(s, n, &pos, &a);
    bool thumb = false;
    const char *cap = NULL;
    size_t capn = 0;
    while (next_arg(s, n, &pos, &a)) {
        if (a.name && in_list(a.name, a.nn, named)) {
            continue;
        }
        if (!a.name) {
            if (in_list(a.s, a.n, opts)) {
                thumb = thumb || word_is(a.s, a.n, "thumb") || word_is(a.s, a.n, "thumbnail") ||
                        word_is(a.s, a.n, "frame") || word_is(a.s, a.n, "framed");
                continue;
            }
            if (a.n > 2 && !memcmp(a.s + a.n - 2, "px", 2)) {
                continue;
            }
        }
        // The whole argument, "=" and all, is the caption.
        cap = a.name ? a.name : a.s;
        capn = (size_t)(a.s + a.n - cap);
    }
    if (!thumb || !cap || !capn) {
        return;
    }
    ob_s(&t->b, "\n\n<i>Picture: ");
    pass1(t, cap, capn, depth + 1);
    ob_s(&t->b, "</i>\n\n");
}

static void pass1(wt *t, const char *s, size_t n, int depth)
{
    obuf *o = &t->b;
    size_t i = 0;
    while (i < n && !o->full) {
        char c = s[i];
        if (c == ESC && i + 1 < n) {
            ob_put(o, s + i, 2);
            i += 2;
            continue;
        }
        if (c == '{' && i + 1 < n && s[i + 1] == '{') {
            size_t e = match_braces(s, n, i);
            if (e) {
                tmpl(t, s + i + 2, e - i - 4, depth);
                i = e;
                continue;
            }
        }
        if (c == '[' && i + 1 < n && s[i + 1] == '[' && link_ns(s + i + 2, n - i - 2, file_ns)) {
            size_t e = match_links(s, n, i);
            if (e) {
                bool alone = depth == 0;
                for (size_t k = i; alone && k > 0 && s[k - 1] != '\n'; k--) {
                    alone = is_sp(s[k - 1]);
                }
                for (size_t k = e; alone && k < n && s[k] != '\n'; k++) {
                    alone = is_sp(s[k]);
                }
                file(t, s + i + 2, e - i - 4, alone, depth);
                i = e;
                continue;
            }
        }
        ob_put(o, &c, 1);
        i++;
    }
}

// --- Pass 2: inline markup ---

static void out(wt *t, const char *s)
{
    wp_puts(t->out, s);
}

static void rollback(wt *t, size_t mark)
{
    if (t->out->len > mark) {
        t->out->len = mark;
        t->out->buf[mark] = 0;
    }
}

static void text(wt *t, const char *s, size_t n)
{
    for (size_t i = 0; i < n && !t->vis; i++) {
        t->vis = !is_sp(s[i]) && s[i] != '\n';
    }
    wp_put_utf8(t->out, s, n);
}

static void put_cp(wt *t, uint32_t cp)
{
    if (cp != ' ' && cp != 0xa0) {
        t->vis = true;
    }
    wp_put_cp(t->out, cp);
}

static void q_open(wt *t, char k)
{
    out(t, k == 'b' ? "<b>" : "<i>");
    t->q[t->nq++] = k;
}

static void q_close_top(wt *t)
{
    char k = t->q[--t->nq];
    out(t, k == 'b' ? "</b>" : "</i>");
}

static bool q_has(const wt *t, char k)
{
    for (int i = 0; i < t->nq; i++) {
        if (t->q[i] == k) {
            return true;
        }
    }
    return false;
}

// Opens k, or closes it with what is inside it and opens those again.
static void q_toggle(wt *t, char k)
{
    int at = -1;
    for (int i = 0; i < t->nq; i++) {
        if (t->q[i] == k) {
            at = i;
        }
    }
    if (at < 0) {
        if (t->nq < 4) {
            q_open(t, k);
        }
        return;
    }
    char again[4];
    int na = 0;
    while (t->nq > at + 1) {
        again[na++] = t->q[t->nq - 1];
        q_close_top(t);
    }
    q_close_top(t);
    while (na) {
        q_open(t, again[--na]);
    }
}

static void q_end(wt *t)
{
    while (t->nq) {
        q_close_top(t);
    }
}

static void quotes(wt *t, size_t r)
{
    if (r == 1) {
        text(t, "'", 1);
        return;
    }
    if (r == 4) {
        text(t, "'", 1);
        r = 3;
    } else if (r > 5) {
        for (size_t k = 0; k < r - 5; k++) {
            text(t, "'", 1);
        }
        r = 5;
    }
    if (r == 2) {
        q_toggle(t, 'i');
    } else if (r == 3) {
        q_toggle(t, 'b');
    } else {
        bool b = q_has(t, 'b'), i = q_has(t, 'i');
        if (b && i) {
            char top = t->q[t->nq - 1];
            q_toggle(t, top);
            q_toggle(t, top == 'b' ? 'i' : 'b');
        } else if (i) {
            q_toggle(t, 'i');
            q_toggle(t, 'b');
        } else {
            q_toggle(t, 'b');
            q_toggle(t, 'i');
        }
    }
}

static uint32_t entity(const char *s, size_t n, size_t *used)
{
    static const struct {
        const char *name;
        uint32_t cp;
    } names[] = {
        {"nbsp", 0xa0},    {"amp", '&'},      {"lt", '<'},        {"gt", '>'},       {"quot", '"'},
        {"apos", '\''},    {"ndash", 0x2013}, {"mdash", 0x2014},  {"minus", 0x2212}, {"times", 0xd7},
        {"divide", 0xf7},  {"deg", 0xb0},     {"hellip", 0x2026}, {"middot", 0xb7},  {"plusmn", 0xb1},
        {"frac12", 0xbd},  {"frac14", 0xbc},  {"frac34", 0xbe},   {"sup1", 0xb9},    {"sup2", 0xb2},
        {"sup3", 0xb3},    {"copy", 0xa9},    {"reg", 0xae},      {"trade", 0x2122}, {"euro", 0x20ac},
        {"pound", 0xa3},   {"cent", 0xa2},    {"yen", 0xa5},      {"sect", 0xa7},    {"para", 0xb6},
        {"laquo", 0xab},   {"raquo", 0xbb},   {"lsquo", 0x2018},  {"rsquo", 0x2019}, {"ldquo", 0x201c},
        {"rdquo", 0x201d}, {"bull", 0x2022},  {"prime", 0x2032},  {"Prime", 0x2033}, {"thinsp", 0x2009},
        {"ensp", 0x2002},  {"emsp", 0x2003},  {"zwj", 0x200d},    {"zwnj", 0x200c},  {"shy", 0xad},
        {"micro", 0xb5},   {"iexcl", 0xa1},   {"iquest", 0xbf},   {"larr", 0x2190},  {"rarr", 0x2192},
        {"le", 0x2264},    {"ge", 0x2265},    {"ne", 0x2260},     {"asymp", 0x2248}, {"infin", 0x221e},
    };
    const char *semi = memchr(s, ';', n < 12 ? n : 12);
    if (n < 3 || !semi) {
        return 0;
    }
    const char *nm = s + 1;
    size_t k = (size_t)(semi - nm);
    *used = k + 2;
    if (k >= 2 && nm[0] == '#') {
        bool x = nm[1] == 'x' || nm[1] == 'X';
        uint32_t v = 0;
        for (size_t i = x ? 2 : 1; i < k; i++) {
            int d = isdigit((uint8_t)nm[i]) ? nm[i] - '0' : x && isxdigit((uint8_t)nm[i]) ? (tolower((uint8_t)nm[i]) - 'a' + 10) : -1;
            if (d < 0 || v > 0x10ffff) {
                return 0;
            }
            v = v * (x ? 16 : 10) + (uint32_t)d;
        }
        return v && v <= 0x10ffff ? v : 0;
    }
    for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
        if (strlen(names[i].name) == k && !memcmp(nm, names[i].name, k)) {
            return names[i].cp;
        }
    }
    return 0;
}

static void inl(wt *t, const char *s, size_t n);

// Text with ESC bytes taken out and a few entities undone, for a link
// target.
static size_t plain(const char *s, size_t n, char *out, size_t size)
{
    size_t o = 0;
    for (size_t i = 0; i < n && o + 4 < size; i++) {
        if (s[i] == ESC) {
            continue;
        }
        if (s[i] == '&') {
            size_t used;
            uint32_t cp = entity(s + i, n - i, &used);
            if (cp) {
                if (cp == 0xa0) {
                    cp = ' ';
                }
                o += cs_utf8(cp, out + o);
                i += used - 1;
                continue;
            }
        }
        out[o++] = s[i] == '_' ? ' ' : s[i];
    }
    out[o] = 0;
    return o;
}

// [[target|label]]trail at s. Returns the bytes used, 0 if it isn't one.
static size_t link(wt *t, const char *s, size_t n)
{
    size_t e = 0;
    int d = 0;
    for (size_t i = 0; i + 1 < n; i++) {
        if (s[i] == ESC) {
            i++;
        } else if (s[i] == '\n') {
            return 0;
        } else if (s[i] == '[' && s[i + 1] == '[') {
            d++;
            i++;
        } else if (s[i] == ']' && s[i + 1] == ']') {
            if (--d == 0) {
                e = i;
                break;
            }
            i++;
        }
    }
    if (!e) {
        return 0;
    }
    const char *in = s + 2;
    size_t inn = e - 2, used = e + 2;
    size_t p = 0;
    while (p < inn && in[p] != '|') {
        p += in[p] == ESC ? 2 : 1;
    }
    bool piped = p < inn;
    const char *tg = in, *lb = piped ? in + p + 1 : NULL;
    size_t tn = piped ? p : inn, ln = piped ? inn - p - 1 : 0;
    trim(&tg, &tn);
    if (lb) {
        trim(&lb, &ln);
    }
    bool colon = tn && tg[0] == ':';
    if (colon) {
        tg++;
        tn--;
        trim(&tg, &tn);
    }
    const char *c = memchr(tg, ':', tn);
    if (c && !colon && (link_ns(tg, tn, cat_ns) || link_ns(tg, tn, file_ns))) {
        return used;
    }
    if (c) {
        size_t pn = (size_t)(c - tg);
        bool lower = pn > 0;
        for (size_t i = 0; i < pn; i++) {
            lower = lower && ((tg[i] >= 'a' && tg[i] <= 'z') || tg[i] == '-');
        }
        if (lower) {
            // Interwiki: another language's article is dropped; other
            // wikis show only the text.
            if (!colon && !piped && wp_lang_valid(tg, pn)) {
                return used;
            }
            if (lb && ln) {
                inl(t, lb, ln);
            } else {
                text(t, c + 1, tn - pn - 1);
            }
            return used;
        }
    }
    size_t tr = 0;
    while (used + tr < n && s[used + tr] >= 'a' && s[used + tr] <= 'z') {
        tr++;
    }
    // The label: as given, or the target (without "Namespace:" and a
    // closing "(...)" or what follows a comma, for "[[Target|]]").
    if (!lb) {
        lb = tg;
        ln = tn;
    } else if (!ln) {
        lb = tg;
        ln = tn;
        if (c) {
            lb = c + 1;
            ln = tn - (size_t)(c + 1 - tg);
        }
        bool paren = false;
        if (ln && lb[ln - 1] == ')') {
            for (size_t i = ln; i > 1; i--) {
                if (lb[i - 1] == '(' && lb[i - 2] == ' ') {
                    ln = i - 2;
                    paren = true;
                    break;
                }
            }
        }
        // "Paris, Texas" gives "Paris".
        const char *comma = paren ? NULL : memchr(lb, ',', ln);
        if (comma) {
            ln = (size_t)(comma - lb);
        }
        trim(&lb, &ln);
    }
    const char *hash = memchr(tg, '#', tn);
    size_t pn = hash ? (size_t)(hash - tg) : tn;
    char title[WP_TITLE_MAX], abs[URLX_MAX];
    size_t tl = pn ? plain(tg, pn, title, sizeof(title)) : 0;
    // Wikipedia's titles start with a capital.
    if (tl && title[0] >= 'a' && title[0] <= 'z') {
        title[0] = (char)(title[0] - 'a' + 'A');
    }
    if (!tl || t->in_link || !wp_article_url(t->o->c->lang, title, tl, abs, sizeof(abs))) {
        inl(t, lb, ln);
        text(t, s + used, tr);
        return used + tr;
    }
    wp_put_href(t->out, t->o->c, abs);
    t->in_link = true;
    inl(t, lb, ln);
    text(t, s + used, tr);
    t->in_link = false;
    out(t, "</a>");
    return used + tr;
}

// [http://... label] at s. Returns the bytes used, 0 if it isn't one.
static size_t extlink(wt *t, const char *s, size_t n)
{
    static const char *const schemes[] = {"http://", "https://", "//", "ftp://"};
    bool ok = false;
    for (size_t i = 0; i < sizeof(schemes) / sizeof(schemes[0]) && !ok; i++) {
        size_t k = strlen(schemes[i]);
        ok = n > k + 1 && !strncasecmp(s + 1, schemes[i], k);
    }
    if (!ok) {
        return 0;
    }
    size_t e = 1;
    while (e < n && s[e] != ']' && s[e] != '\n') {
        e++;
    }
    if (e >= n || s[e] != ']') {
        return 0;
    }
    size_t u = 1;
    while (u < e && !is_sp(s[u])) {
        u++;
    }
    const char *lb = s + u;
    size_t ln = e - u;
    trim(&lb, &ln);
    char url[URLX_MAX];
    size_t o = 0;
    if (s[1] == '/') {
        memcpy(url, "https:", 6);
        o = 6;
    }
    for (size_t i = 1; i < u && o + 1 < sizeof(url); i++) {
        if (s[i] == ESC) {
            continue;
        }
        if (s[i] == '&' && u - i >= 5 && !memcmp(s + i, "&amp;", 5)) {
            i += 4;
        }
        url[o++] = s[i];
    }
    url[o] = 0;
    if (t->in_link) {
        inl(t, lb, ln);
        return e + 1;
    }
    wp_put_href(t->out, t->o->c, url);
    t->in_link = true;
    if (ln) {
        inl(t, lb, ln);
    } else {
        text(t, "[link]", 6);
    }
    t->in_link = false;
    out(t, "</a>");
    return e + 1;
}

// An HTML tag in the text: kept, changed or dropped. Returns the bytes
// used, 0 if it isn't a tag.
static size_t tag(wt *t, const char *s, size_t n)
{
    char name[16];
    bool close, self;
    size_t tl = tag_at(s, n, name, sizeof(name), &close, &self);
    if (!tl) {
        return 0;
    }
    static const struct {
        const char *name, *open, *close;
    } map[] = {
        {"b", "<b>", "</b>"},       {"strong", "<b>", "</b>"}, {"i", "<i>", "</i>"},     {"em", "<i>", "</i>"},
        {"var", "<i>", "</i>"},     {"cite", "<i>", "</i>"},   {"dfn", "<i>", "</i>"},   {"code", "<code>", "</code>"},
        {"tt", "<code>", "</code>"}, {"kbd", "<code>", "</code>"}, {"samp", "<code>", "</code>"},
        {"pre", "<pre>", "</pre>"}, {"blockquote", "<blockquote>", "</blockquote>"}, {"hr", "<hr>", ""},
        {"table", "<table border=\"1\">", "</table>"}, {"tr", "<tr>", "</tr>"}, {"td", "<td>", "</td>"},
        {"th", "<th>", "</th>"},    {"ul", "<ul>", "</ul>"},   {"ol", "<ol>", "</ol>"},  {"li", "<li>", "</li>"},
        {"dl", "<dl>", "</dl>"},    {"dt", "<dt>", "</dt>"},   {"dd", "<dd>", "</dd>"},
    };
    if (!strcmp(name, "br")) {
        // In a value, a comma only after some text.
        if (!t->comma) {
            out(t, "<br>");
        } else if (t->vis) {
            out(t, ", ");
        }
        return tl;
    }
    if (!strcmp(name, "sup") && !close) {
        size_t cl;
        const char *e = find_close(s + tl, n - tl, "sup", &cl);
        if (e) {
            const char *c = s + tl;
            size_t cn = (size_t)(e - c);
            trim(&c, &cn);
            if (cn == 1 && (c[0] == '1' || c[0] == '2' || c[0] == '3')) {
                put_cp(t, c[0] == '1' ? 0xb9 : c[0] == '2' ? 0xb2 : 0xb3);
                return (size_t)(e - s) + cl;
            }
        }
        text(t, "^", 1);
        return tl;
    }
    for (size_t i = 0; i < sizeof(map) / sizeof(map[0]); i++) {
        if (!strcmp(map[i].name, name)) {
            out(t, close ? map[i].close : map[i].open);
            return tl;
        }
    }
    return tl;
}

static void inl(wt *t, const char *s, size_t n)
{
    size_t i = 0;
    while (i < n && !t->out->full) {
        size_t r = i;
        while (r < n && s[r] != ESC && s[r] != '\'' && s[r] != '[' && s[r] != '<' && s[r] != '&' && s[r] != '\n') {
            r++;
        }
        if (r > i) {
            text(t, s + i, r - i);
            i = r;
            continue;
        }
        char c = s[i];
        size_t k = 0;
        if (c == ESC) {
            if (i + 1 < n) {
                if (s[i + 1] == '\n') {
                    out(t, "\n");
                } else {
                    text(t, s + i + 1, 1);
                }
            }
            i += 2;
            continue;
        }
        if (c == '\'') {
            size_t q = 1;
            while (i + q < n && s[i + q] == '\'') {
                q++;
            }
            quotes(t, q);
            i += q;
            continue;
        }
        if (c == '\n') {
            out(t, t->comma ? ", " : " ");
            i++;
            continue;
        }
        if (c == '[') {
            k = i + 1 < n && s[i + 1] == '[' ? link(t, s + i, n - i) : extlink(t, s + i, n - i);
        } else if (c == '<') {
            k = tag(t, s + i, n - i);
        } else if (c == '&') {
            size_t used;
            uint32_t cp = entity(s + i, n - i, &used);
            if (cp) {
                put_cp(t, cp);
                k = used;
            }
        }
        if (k) {
            i += k;
        } else {
            text(t, s + i, 1);
            i++;
        }
    }
}

// One line of inline markup, with '' and ''' closed at its end.
static void line(wt *t, const char *s, size_t n)
{
    inl(t, s, n);
    q_end(t);
}

// Infobox lines written to B since m: joined with ", ", list marks off.
static void ib_render(wt *t, size_t m)
{
    const char *s = t->b.buf + m;
    size_t n = t->b.len - m;
    inl_lines(t, s, n);
}

static void inl_lines(wt *t, const char *s, size_t n)
{
    bool first = true;
    size_t i = 0;
    while (i < n) {
        size_t k = i;
        while (k < n && s[k] != '\n') {
            k += s[k] == ESC ? 2 : 1;
        }
        if (k > n) {
            k = n;
        }
        const char *l = s + i;
        size_t ln = k - i;
        while (ln && (is_sp(*l) || strchr("*#:;", *l))) {
            l++;
            ln--;
        }
        trim(&l, &ln);
        if (ln) {
            size_t mark = t->out->len;
            bool vis = t->vis;
            t->vis = false;
            if (!first) {
                out(t, ", ");
            }
            line(t, l, ln);
            if (!t->vis) {
                rollback(t, mark);
            } else {
                first = false;
            }
            t->vis = t->vis || vis;
        }
        i = k + 1;
    }
}

// --- Pass 2: blocks ---

static bool next_line(const char *s, size_t n, size_t *pos, const char **ls, size_t *ll)
{
    if (*pos >= n) {
        return false;
    }
    size_t i = *pos;
    while (i < n && s[i] != '\n') {
        i += s[i] == ESC ? 2 : 1;
    }
    if (i > n) {
        i = n;
    }
    *ls = s + *pos;
    *ll = i - *pos;
    *pos = i + 1;
    while (*ll && is_sp((*ls)[*ll - 1]) && !(*ll >= 2 && (*ls)[*ll - 2] == ESC)) {
        (*ll)--;
    }
    return true;
}

static void close_para(wt *t)
{
    if (t->para) {
        out(t, "</p>\n");
        t->para = false;
    }
}

static const char *list_tag(char c, bool close)
{
    if (c == '*') {
        return close ? "</ul>\n" : "<ul>";
    }
    if (c == '#') {
        return close ? "</ol>\n" : "<ol>";
    }
    return close ? "</dl>\n" : "<dl>";
}

static const char *item_tag(char c, bool close)
{
    if (c == '*' || c == '#') {
        return close ? "</li>\n" : "<li>";
    }
    if (c == ';') {
        return close ? "</dt>\n" : "<dt>";
    }
    return close ? "</dd>\n" : "<dd>";
}

static void close_lists(wt *t, int keep)
{
    while (t->nlist > keep) {
        t->nlist--;
        out(t, item_tag(t->item[t->nlist], true));
        out(t, list_tag(t->list[t->nlist], true));
    }
}

static bool same_list(char a, char b)
{
    return a == b || ((a == ':' || a == ';') && (b == ':' || b == ';'));
}

static void list_line(wt *t, const char *s, size_t n)
{
    size_t k = 0;
    while (k < n && k < 15 && (s[k] == '*' || s[k] == '#' || s[k] == ':' || s[k] == ';')) {
        k++;
    }
    size_t mark = t->out->len;
    char list[16], item[16];
    int nl = t->nlist;
    bool para = t->para;
    memcpy(list, t->list, sizeof(list));
    memcpy(item, t->item, sizeof(item));
    close_para(t);
    int common = 0;
    while (common < nl && common < (int)k && same_list(t->list[common], s[common])) {
        common++;
    }
    close_lists(t, common);
    if (common == (int)k) {
        int d = (int)k - 1;
        out(t, item_tag(t->item[d], true));
        t->item[d] = s[d];
        out(t, item_tag(s[d], false));
    } else {
        for (int d = common; d < (int)k; d++) {
            out(t, list_tag(s[d], false));
            out(t, item_tag(s[d], false));
            t->list[d] = s[d];
            t->item[d] = s[d];
        }
        t->nlist = (int)k;
    }
    const char *c = s + k;
    size_t cn = n - k;
    trim(&c, &cn);
    t->vis = false;
    if (s[k - 1] == ';') {
        // ";term : definition" on one line
        size_t p = 0;
        int sq = 0;
        for (; p < cn; p++) {
            if (c[p] == ESC) {
                p++;
            } else if (c[p] == '[') {
                sq++;
            } else if (c[p] == ']' && sq) {
                sq--;
            } else if (c[p] == ':' && !sq) {
                break;
            }
        }
        if (p < cn) {
            line(t, c, p);
            out(t, item_tag(';', true));
            t->item[k - 1] = ':';
            out(t, item_tag(':', false));
            line(t, c + p + 1, cn - p - 1);
        } else {
            line(t, c, cn);
        }
    } else {
        line(t, c, cn);
    }
    if (!t->vis) {
        rollback(t, mark);
        t->nlist = nl;
        t->para = para;
        memcpy(t->list, list, sizeof(list));
        memcpy(t->item, item, sizeof(item));
    }
}

static bool heading(wt *t, const char *s, size_t n)
{
    if (n < 3 || s[0] != '=' || s[n - 1] != '=') {
        return false;
    }
    size_t a = 0, z = 0;
    while (a < n && s[a] == '=') {
        a++;
    }
    while (z < n && s[n - 1 - z] == '=') {
        z++;
    }
    if (a >= n) {
        return false;
    }
    size_t lv = a < z ? a : z;
    if (lv > 6) {
        lv = 6;
    }
    const char *c = s + lv;
    size_t cn = n - 2 * lv;
    trim(&c, &cn);
    close_para(t);
    close_lists(t, 0);
    const char *h = lv <= 2 ? "h3" : lv == 3 ? "h4" : "h5";
    char tagb[8];
    size_t mark = t->out->len;
    snprintf(tagb, sizeof(tagb), "<%s>", h);
    out(t, tagb);
    t->vis = false;
    line(t, c, cn);
    if (!t->vis) {
        rollback(t, mark);
    } else {
        snprintf(tagb, sizeof(tagb), "</%s>\n", h);
        out(t, tagb);
    }
    return true;
}

static void lead(const char *s, size_t n, const char **x, size_t *xn)
{
    while (n && (is_sp(*s) || *s == ':')) {
        s++;
        n--;
    }
    *x = s;
    *xn = n;
}

static bool starts2(const char *x, size_t xn, char a, char b)
{
    return xn >= 2 && x[0] == a && x[1] == b;
}

typedef struct {
    const char *s;
    size_t n, pos;
    bool head;
} cellit;

// The next cell on a table line, attributes ("style=...|") taken off.
static bool next_cell(cellit *it, const char **c, size_t *cn)
{
    if (it->pos > it->n) {
        return false;
    }
    size_t i = it->pos;
    int sq = 0;
    for (; i < it->n; i++) {
        char ch = it->s[i];
        if (ch == ESC) {
            i++;
            continue;
        }
        if (ch == '[' && i + 1 < it->n && it->s[i + 1] == '[') {
            sq++;
            i++;
        } else if (ch == ']' && i + 1 < it->n && it->s[i + 1] == ']' && sq) {
            sq--;
            i++;
        } else if (!sq && i + 1 < it->n &&
                   ((ch == '|' && it->s[i + 1] == '|') || (it->head && ch == '!' && it->s[i + 1] == '!'))) {
            break;
        }
    }
    if (i > it->n) {
        i = it->n;
    }
    const char *v = it->s + it->pos;
    size_t vn = i - it->pos;
    it->pos = i + 2;
    sq = 0;
    for (size_t k = 0; k < vn; k++) {
        if (v[k] == ESC) {
            k++;
        } else if (v[k] == '[') {
            sq++;
        } else if (v[k] == ']' && sq) {
            sq--;
        } else if (v[k] == '|' && !sq) {
            if (memchr(v, '=', k)) {
                v += k + 1;
                vn -= k + 1;
            }
            break;
        }
    }
    trim(&v, &vn);
    *c = v;
    *cn = vn;
    return true;
}

static void cell_init(cellit *it, const char *x, size_t xn)
{
    it->s = x + 1;
    it->n = xn - 1;
    it->pos = 0;
    it->head = x[0] == '!';
}

// A cell's continuation line: list marks off.
static void cont_line(wt *t, const char *x, size_t xn, const char *sep)
{
    while (xn && (is_sp(*x) || strchr("*#:;", *x))) {
        x++;
        xn--;
    }
    if (!xn) {
        return;
    }
    size_t mark = t->out->len;
    bool vis = t->vis;
    t->vis = false;
    out(t, sep);
    line(t, x, xn);
    if (!t->vis) {
        rollback(t, mark);
    }
    t->vis = t->vis || vis;
}

typedef struct {
    bool row;               // a row is open
    int cell;               // 0, 'd' or 'h' for the open cell
    bool any;
} tstate;

static void flat_cell(wt *t, tstate *ts, const char *c, size_t cn, bool head)
{
    size_t mark = t->out->len;
    out(t, ts->row ? ", " : "<p>");
    t->vis = false;
    if (head) {
        out(t, "<b>");
    }
    line(t, c, cn);
    if (head) {
        out(t, "</b>");
    }
    if (!t->vis) {
        rollback(t, mark);
    } else {
        ts->row = true;
        ts->any = true;
    }
}

static void flat_row_end(wt *t, tstate *ts)
{
    if (ts->row) {
        out(t, "</p>\n");
    }
    ts->row = false;
}

// A {| ... |} table from the line at s[at]; returns where the next line
// starts. Simple ones become HTML tables, wide or nested ones lines of
// "cell, cell".
static size_t table(wt *t, const char *s, size_t n, size_t at)
{
    size_t pos = at, end = n;
    const char *ls, *x;
    size_t ll, xn;
    int depth = 0, cols = 0, maxc = 0;
    bool nested = false;
    const char *cap = NULL;
    size_t capn = 0;
    while (next_line(s, n, &pos, &ls, &ll)) {
        lead(ls, ll, &x, &xn);
        if (starts2(x, xn, '{', '|')) {
            if (++depth > 1) {
                nested = true;
            }
        } else if (starts2(x, xn, '|', '}')) {
            if (--depth == 0) {
                end = pos;
                break;
            }
        } else if (depth == 1 && starts2(x, xn, '|', '-')) {
            cols = 0;
        } else if (depth == 1 && starts2(x, xn, '|', '+')) {
            if (!cap) {
                cap = x + 2;
                capn = xn - 2;
                while (capn && (*cap == ' ' || *cap == '\t')) {
                    cap++;
                    capn--;
                }
            }
        } else if (depth == 1 && xn && (x[0] == '|' || x[0] == '!')) {
            cellit it;
            const char *c;
            size_t cn;
            cell_init(&it, x, xn);
            while (next_cell(&it, &c, &cn)) {
                cols++;
            }
            if (cols > maxc) {
                maxc = cols;
            }
        }
    }
    if (end > n) {
        end = n;
    }
    bool flat = nested || maxc > WT_TABLE_COLS;
    if (cap) {
        size_t mark = t->out->len;
        out(t, "<p><b>");
        t->vis = false;
        line(t, cap, capn);
        if (t->vis) {
            out(t, "</b></p>\n");
        } else {
            rollback(t, mark);
        }
    }
    size_t mark = t->out->len;
    tstate ts = {false, 0, false};
    if (!flat) {
        out(t, "<table border=\"1\">\n");
    }
    pos = at;
    next_line(s, n, &pos, &ls, &ll);
    depth = 1;
    while (pos < end && next_line(s, end, &pos, &ls, &ll)) {
        lead(ls, ll, &x, &xn);
        if (starts2(x, xn, '{', '|')) {
            depth++;
            if (flat) {
                flat_row_end(t, &ts);
            }
            continue;
        }
        if (starts2(x, xn, '|', '}')) {
            if (--depth == 0) {
                break;
            }
            if (flat) {
                flat_row_end(t, &ts);
            }
            continue;
        }
        if (starts2(x, xn, '|', '-')) {
            if (flat) {
                flat_row_end(t, &ts);
            } else {
                if (ts.cell) {
                    out(t, ts.cell == 'h' ? "</th>" : "</td>");
                }
                if (ts.row) {
                    out(t, "</tr>\n");
                }
                ts.cell = 0;
                ts.row = false;
            }
            continue;
        }
        if (starts2(x, xn, '|', '+')) {
            if (depth > 1) {
                flat_cell(t, &ts, x + 2, xn - 2, true);
            }
            continue;
        }
        if (xn && (x[0] == '|' || x[0] == '!')) {
            cellit it;
            const char *c;
            size_t cn;
            cell_init(&it, x, xn);
            while (next_cell(&it, &c, &cn)) {
                if (flat) {
                    flat_cell(t, &ts, c, cn, it.head);
                    ts.cell = 'd';
                    continue;
                }
                if (ts.cell) {
                    out(t, ts.cell == 'h' ? "</th>" : "</td>");
                }
                if (!ts.row) {
                    out(t, "<tr>");
                    ts.row = true;
                }
                ts.cell = it.head ? 'h' : 'd';
                out(t, it.head ? "<th>" : "<td>");
                line(t, c, cn);
                ts.any = true;
            }
            continue;
        }
        if (flat) {
            while (xn && (is_sp(*x) || strchr("*#:;", *x))) {
                x++;
                xn--;
            }
            if (xn) {
                flat_cell(t, &ts, x, xn, false);
            }
        } else if (ts.cell) {
            cont_line(t, x, xn, "<br>");
        }
    }
    if (flat) {
        flat_row_end(t, &ts);
    } else {
        if (ts.cell) {
            out(t, ts.cell == 'h' ? "</th>" : "</td>");
        }
        if (ts.row) {
            out(t, "</tr>\n");
        }
        out(t, "</table>\n");
    }
    if (!ts.any) {
        rollback(t, mark);
    }
    return end;
}

static bool block_tag(const char *x, size_t xn)
{
    static const char *const tags[] = {"<pre", "<blockquote", "</blockquote", "<div", "</div", "<center",
                                       "</center", "<table", "</table", NULL};
    for (int i = 0; tags[i]; i++) {
        size_t k = strlen(tags[i]);
        if (xn > k && !strncasecmp(x, tags[i], k) && (x[k] == '>' || is_sp(x[k]))) {
            return true;
        }
    }
    return false;
}

static void blocks(wt *t, const char *s, size_t n)
{
    size_t pos = 0;
    const char *ls;
    size_t ll;
    while (!t->out->full) {
        size_t at = pos;
        if (!next_line(s, n, &pos, &ls, &ll)) {
            break;
        }
        const char *x = ls;
        size_t xn = ll;
        while (xn && is_sp(*x)) {
            x++;
            xn--;
        }
        if (!xn) {
            close_para(t);
            close_lists(t, 0);
            continue;
        }
        size_t c = 0;
        while (c < xn && x[c] == ':') {
            c++;
        }
        if (starts2(x + c, xn - c, '{', '|')) {
            close_para(t);
            close_lists(t, 0);
            pos = table(t, s, n, at);
            continue;
        }
        if (heading(t, x, xn)) {
            continue;
        }
        if (xn >= 4 && !memcmp(x, "----", 4)) {
            close_para(t);
            close_lists(t, 0);
            out(t, "<hr>\n");
            continue;
        }
        if (x[0] == '*' || x[0] == '#' || x[0] == ':' || x[0] == ';') {
            list_line(t, x, xn);
            continue;
        }
        if (block_tag(x, xn)) {
            close_para(t);
            close_lists(t, 0);
            line(t, x, xn);
            out(t, "\n");
            continue;
        }
        close_lists(t, 0);
        size_t mark = t->out->len;
        bool para = t->para;
        out(t, para ? "\n" : "<p>");
        t->para = true;
        t->vis = false;
        line(t, x, xn);
        if (!t->vis) {
            rollback(t, mark);
            t->para = para;
        }
    }
    close_para(t);
    close_lists(t, 0);
}

size_t wt_work_size(size_t n)
{
    return 3 * n + 8192;
}

void wt_convert(const char *src, size_t n, const wt_opts *o, char *work, size_t wsize, wp_buf *out, wp_buf *ib)
{
    wt *t = &(wt){0};
    t->o = o;
    t->out = out;
    t->ib = ib;
    size_t half = wsize / 2;
    t->a = (obuf){work, 0, half, false};
    t->b = (obuf){work + half, 0, wsize - half, false};
    pass0(t, src, n);
    pass1(t, t->a.buf, t->a.len, 0);
    blocks(t, t->b.buf, t->b.len);
    if (t->a.full || t->b.full) {
        wp_puts(out, "<p>(The rest of this section is too long to show.)</p>\n");
    }
}
