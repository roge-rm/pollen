// SPDX-License-Identifier: GPL-3.0-or-later
// Phone book parsing, number matching and rewriting. See phonebook.h.
#include "phonebook.h"
#include <ctype.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>

const char phonebook_example[] =
    "# Pollen phone book. Dial a number listed here from a terminal app to\n"
    "# reach that BBS over Telnet; any other number goes to the internet (PPP).\n"
    "# One entry a line: NUMBER HOST[:PORT] [raw] NAME\n"
    "# The port is 23 if left out. raw is for hosts that don't speak Telnet.\n"
    "# strict on makes numbers that aren't listed answer NO CARRIER.\n"
    "#\n"
    "# 5551000 bbs.example.com:23 Example BBS\n"
    "# 5551001 example.org:2323 raw Another BBS\n"
    "strict off\n";

static bool space(char c) { return c == ' ' || c == '\t'; }

// src into dst, cut to fit.
static void copy(char *dst, size_t size, const char *src)
{
    size_t n = strlen(src);
    if (n >= size) {
        n = size - 1;
    }
    memcpy(dst, src, n);
    dst[n] = 0;
}

// The next word from *p (up to end), or false if there's none.
static bool word(const char **p, const char *end, const char **w, size_t *n)
{
    while (*p < end && space(**p)) {
        (*p)++;
    }
    if (*p >= end) {
        return false;
    }
    *w = *p;
    while (*p < end && !space(**p)) {
        (*p)++;
    }
    *n = (size_t)(*p - *w);
    return true;
}

static bool word_is(const char *w, size_t n, const char *s)
{
    return n == strlen(s) && strncasecmp(w, s, n) == 0;
}

// The line without its CR.
static size_t trim_cr(const char *line, size_t len)
{
    while (len && (line[len - 1] == '\r' || space(line[len - 1]))) {
        len--;
    }
    return len;
}

// HOST[:PORT] into e's host and port. False if it can't be used.
static bool host_port(const char *w, size_t n, phonebook_entry *e)
{
    const char *colon = memchr(w, ':', n);
    size_t hn = colon ? (size_t)(colon - w) : n;
    if (hn == 0 || hn >= sizeof(e->host)) {
        return false;
    }
    memcpy(e->host, w, hn);
    e->host[hn] = 0;
    e->port = PHONEBOOK_PORT;
    if (colon) {
        const char *p = colon + 1, *end = w + n;
        unsigned long port = 0;
        if (p == end || end - p > 5) {
            return false;
        }
        for (; p < end; p++) {
            if (!isdigit((unsigned char)*p)) {
                return false;
            }
            port = port * 10 + (unsigned long)(*p - '0');
        }
        if (port == 0 || port > 65535) {
            return false;
        }
        e->port = (uint16_t)port;
    }
    return true;
}

static bool has_digit(const char *w, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        if (isdigit((unsigned char)w[i])) {
            return true;
        }
    }
    return false;
}

bool phonebook_parse_line(const char *line, size_t len, phonebook_entry *e)
{
    const char *p = line, *end = line + trim_cr(line, len);
    const char *w;
    size_t n;
    memset(e, 0, sizeof(*e));
    if (!word(&p, end, &w, &n) || w[0] == '#' || word_is(w, n, "strict")) {
        return false;
    }
    if (n >= sizeof(e->number) || !has_digit(w, n)) {
        return false;
    }
    memcpy(e->number, w, n);
    if (!word(&p, end, &w, &n) || !host_port(w, n, e)) {
        return false;
    }
    const char *rest = p;
    if (word(&p, end, &w, &n) && word_is(w, n, "raw")) {
        e->raw = true;
        rest = p;
    }
    while (rest < end && space(*rest)) {
        rest++;
    }
    size_t nn = (size_t)(end - rest);
    if (nn >= sizeof(e->name)) {
        nn = sizeof(e->name) - 1;
    }
    if (nn) {
        memcpy(e->name, rest, nn);
        e->name[nn] = 0;
    } else {
        copy(e->name, sizeof(e->name), e->host);
    }
    return true;
}

// A "strict on|off" line: 1 or 0, else -1.
static int strict_line(const char *line, size_t len)
{
    const char *p = line, *end = line + trim_cr(line, len);
    const char *w;
    size_t n;
    if (!word(&p, end, &w, &n) || !word_is(w, n, "strict") || !word(&p, end, &w, &n)) {
        return -1;
    }
    return word_is(w, n, "on") ? 1 : word_is(w, n, "off") ? 0 : -1;
}

static bool strict_word(const char *line, size_t len)
{
    const char *p = line, *end = line + len;
    const char *w;
    size_t n;
    return word(&p, end, &w, &n) && word_is(w, n, "strict");
}

void phonebook_parse(phonebook *pb, const char *text, size_t len)
{
    pb->count = 0;
    pb->strict = false;
    const char *p = text, *end = text + len;
    while (p < end) {
        const char *nl = memchr(p, '\n', (size_t)(end - p));
        size_t n = nl ? (size_t)(nl - p) : (size_t)(end - p);
        int s = strict_line(p, n);
        if (s >= 0) {
            pb->strict = s == 1;
        } else if (pb->count < PHONEBOOK_MAX && phonebook_parse_line(p, n, &pb->e[pb->count])) {
            pb->count++;
        }
        p += n + (nl ? 1 : 0);
    }
}

void phonebook_format(const phonebook_entry *e, char *out, size_t size)
{
    snprintf(out, size, "%s %s:%u%s %s", e->number, e->host, (unsigned)e->port,
             e->raw ? " raw" : "", e->name);
}

// The digits (and * #) of a number, up to size - 1 of them.
static void digits_of(const char *s, char *out, size_t size)
{
    size_t n = 0;
    for (; *s && n + 1 < size; s++) {
        if (isdigit((unsigned char)*s) || *s == '*' || *s == '#') {
            out[n++] = *s;
        }
    }
    out[n] = 0;
}

bool phonebook_same_number(const char *a, const char *b)
{
    char da[64], db[64];
    digits_of(a, da, sizeof(da));
    digits_of(b, db, sizeof(db));
    return da[0] && strcmp(da, db) == 0;
}

bool phonebook_dial_host(const char *dialled, phonebook_entry *out, bool *bad)
{
    const char *p = dialled;
    while (space(*p)) {
        p++;
    }
    char c = (char)toupper((unsigned char)*p);
    if (c == 'T' || c == 'P') {
        p++;
    }
    while (space(*p)) {
        p++;
    }
    bool host = false;
    for (const char *q = p; *q; q++) {
        char u = (char)toupper((unsigned char)*q);
        if (*q == ':' || (isalpha((unsigned char)u) && u != 'T' && u != 'P' && u != 'W')) {
            host = true;
            break;
        }
    }
    *bad = false;
    if (!host) {
        return false;
    }
    memset(out, 0, sizeof(*out));
    const char *end = p + strlen(p);
    while (end > p && space(end[-1])) {
        end--;
    }
    size_t n = (size_t)(end - p);
    if (memchr(p, ' ', n) || memchr(p, '\t', n) || !host_port(p, n, out)) {
        *bad = true;
        return true;
    }
    copy(out->name, sizeof(out->name), out->host);
    return true;
}

phonebook_route phonebook_route_dial(const phonebook *pb, const char *dialled,
                                     phonebook_entry *out)
{
    bool bad;
    if (phonebook_dial_host(dialled, out, &bad)) {
        return bad ? PHONEBOOK_REFUSE : PHONEBOOK_BBS;
    }
    for (int i = 0; pb && i < pb->count; i++) {
        if (phonebook_same_number(pb->e[i].number, dialled)) {
            *out = pb->e[i];
            return PHONEBOOK_BBS;
        }
    }
    return pb && pb->strict ? PHONEBOOK_REFUSE : PHONEBOOK_PPP;
}

typedef struct {
    char *out;
    size_t size, len;
    bool full;
} writer;

static void put(writer *w, const char *s, size_t n)
{
    if (w->len + n > w->size) {
        w->full = true;
        return;
    }
    memcpy(w->out + w->len, s, n);
    w->len += n;
}

long phonebook_rewrite(const char *in, size_t len, char *out, size_t size, const char *del,
                       const char *add, int strict, int *removed)
{
    writer w = {.out = out, .size = size};
    int dropped = 0;
    bool strict_done = false;
    // New lines end like the file's first one.
    const char *first = memchr(in, '\n', len);
    const char *eol = first && first > in && first[-1] == '\r' ? "\r\n" : "\n";
    const char *strict_text = strict == 1 ? "strict on" : "strict off";
    const char *p = in, *end = in + len;
    while (p < end) {
        const char *nl = memchr(p, '\n', (size_t)(end - p));
        size_t n = nl ? (size_t)(nl - p) : (size_t)(end - p);
        phonebook_entry e;
        if (del && phonebook_parse_line(p, n, &e) && phonebook_same_number(e.number, del)) {
            dropped++;
        } else if (strict >= 0 && strict_word(p, n)) {
            // The first strict line is replaced, any others dropped.
            if (!strict_done) {
                strict_done = true;
                put(&w, strict_text, strlen(strict_text));
                put(&w, eol, strlen(eol));
            }
        } else {
            put(&w, p, n);
            if (nl) {
                put(&w, "\n", 1);
            } else if (n) {
                put(&w, eol, strlen(eol));
            }
        }
        p += n + (nl ? 1 : 0);
    }
    if (strict >= 0 && !strict_done) {
        put(&w, strict_text, strlen(strict_text));
        put(&w, eol, strlen(eol));
    }
    if (add) {
        put(&w, add, strlen(add));
        put(&w, eol, strlen(eol));
    }
    if (removed) {
        *removed = dropped;
    }
    return w.full ? -1 : (long)w.len;
}
