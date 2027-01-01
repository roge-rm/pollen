// SPDX-License-Identifier: GPL-3.0-or-later
// See httpx.h.
#include "httpx.h"
#include <ctype.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include "charset.h"

size_t httpx_head_len(const char *buf, size_t len)
{
    for (size_t i = 0; i < len; i++) {
        if (buf[i] != '\n') {
            continue;
        }
        if (i + 1 < len && buf[i + 1] == '\n') {
            return i + 2;
        }
        if (i + 2 < len && buf[i + 1] == '\r' && buf[i + 2] == '\n') {
            return i + 3;
        }
    }
    return 0;
}

int httpx_status(const char *head, size_t len)
{
    if (len < 12 || strncmp(head, "HTTP/", 5) != 0) {
        return -1;
    }
    size_t i = 5;
    while (i < len && head[i] != ' ') {
        i++;
    }
    while (i < len && head[i] == ' ') {
        i++;
    }
    if (i + 3 > len || !isdigit((unsigned char)head[i]) || !isdigit((unsigned char)head[i + 1]) ||
        !isdigit((unsigned char)head[i + 2])) {
        return -1;
    }
    return (head[i] - '0') * 100 + (head[i + 1] - '0') * 10 + (head[i + 2] - '0');
}

long httpx_skip_info(char *buf, size_t *len, int *skipped, int max)
{
    for (;;) {
        size_t hl = httpx_head_len(buf, *len);
        if (!hl) {
            return 0;
        }
        int s = httpx_status(buf, hl);
        if (s < 100 || s >= 200) {
            return (long)hl;
        }
        if (++*skipped > max) {
            return -1;
        }
        memmove(buf, buf + hl, *len - hl);
        *len -= hl;
        buf[*len] = 0;
    }
}

bool httpx_request_line(const char *head, size_t len, char *method, size_t msize, const char **target,
                        size_t *tlen)
{
    size_t i = 0;
    while (i < len && isupper((unsigned char)head[i])) {
        i++;
    }
    if (!i || i >= msize || i >= len || head[i] != ' ') {
        return false;
    }
    memcpy(method, head, i);
    method[i] = 0;
    while (i < len && head[i] == ' ') {
        i++;
    }
    size_t t = i;
    while (i < len && head[i] != ' ' && head[i] != '\r' && head[i] != '\n') {
        i++;
    }
    if (i == t) {
        return false;
    }
    *target = head + t;
    *tlen = i - t;
    return true;
}

bool httpx_next_header(const char *head, size_t len, size_t *pos, const char **name, size_t *nlen,
                       const char **val, size_t *vlen)
{
    size_t i = *pos;
    if (i == 0) {
        while (i < len && head[i] != '\n') {
            i++;
        }
        i++;
    }
    while (i < len) {
        size_t start = i;
        while (i < len && head[i] != '\n') {
            i++;
        }
        size_t end = i;
        i++;
        if (end > start && head[end - 1] == '\r') {
            end--;
        }
        if (end == start) {
            *pos = len;
            return false;
        }
        const char *colon = memchr(head + start, ':', end - start);
        if (!colon) {
            continue;
        }
        size_t n = (size_t)(colon - (head + start));
        while (n && (head[start + n - 1] == ' ' || head[start + n - 1] == '\t')) {
            n--;
        }
        size_t v = (size_t)(colon - head) + 1;
        while (v < end && (head[v] == ' ' || head[v] == '\t')) {
            v++;
        }
        size_t ve = end;
        while (ve > v && (head[ve - 1] == ' ' || head[ve - 1] == '\t')) {
            ve--;
        }
        *name = head + start;
        *nlen = n;
        *val = head + v;
        *vlen = ve - v;
        *pos = i;
        return true;
    }
    *pos = len;
    return false;
}

bool httpx_is(const char *name, size_t nlen, const char *want)
{
    return strlen(want) == nlen && strncasecmp(name, want, nlen) == 0;
}

void httpx_ctype(const char *v, size_t vlen, char *type, size_t tsize, char *charset, size_t csize)
{
    size_t i = 0, o = 0;
    while (i < vlen && v[i] != ';' && v[i] != ' ') {
        if (o + 1 < tsize) {
            type[o++] = (char)tolower((unsigned char)v[i]);
        }
        i++;
    }
    type[o] = 0;
    charset[0] = 0;
    while (i < vlen) {
        while (i < vlen && (v[i] == ';' || v[i] == ' ')) {
            i++;
        }
        size_t k = i;
        while (i < vlen && v[i] != ';') {
            i++;
        }
        if (i - k > 8 && strncasecmp(v + k, "charset=", 8) == 0) {
            k += 8;
            size_t e = i;
            if (k < e && (v[k] == '"' || v[k] == '\'')) {
                k++;
            }
            while (e > k && (v[e - 1] == '"' || v[e - 1] == '\'' || v[e - 1] == ' ')) {
                e--;
            }
            size_t n = e - k < csize - 1 ? e - k : csize - 1;
            memcpy(charset, v + k, n);
            charset[n] = 0;
        }
    }
}

bool httpx_is_html(const char *type)
{
    return !strcmp(type, "text/html") || !strcmp(type, "application/xhtml+xml");
}

size_t httpx_cookie_clean(const char *v, size_t vlen, char *out, size_t size)
{
    size_t o = 0, i = 0;
    bool first = true;
    while (i < vlen) {
        while (i < vlen && (v[i] == ' ' || (!first && v[i] == ';'))) {
            i++;
        }
        size_t k = i;
        while (i < vlen && v[i] != ';') {
            i++;
        }
        size_t e = i;
        while (e > k && v[e - 1] == ' ') {
            e--;
        }
        if (i < vlen) {
            i++;
        }
        if (e == k) {
            first = false;
            continue;
        }
        size_t an = 0;
        while (k + an < e && v[k + an] != '=') {
            an++;
        }
        while (an && v[k + an - 1] == ' ') {
            an--;
        }
        if (!first && (httpx_is(v + k, an, "secure") || httpx_is(v + k, an, "domain") ||
                       httpx_is(v + k, an, "partitioned") || httpx_is(v + k, an, "samesite"))) {
            continue;
        }
        size_t need = (first ? 0 : 2) + (e - k);
        if (o + need >= size) {
            return 0;
        }
        if (!first) {
            out[o++] = ';';
            out[o++] = ' ';
        }
        memcpy(out + o, v + k, e - k);
        o += e - k;
        first = false;
    }
    out[o] = 0;
    return o;
}

size_t httpx_cookie_pair(const char *v, size_t vlen, const char **pair)
{
    size_t i = 0;
    while (i < vlen && v[i] == ' ') {
        i++;
    }
    size_t k = i;
    while (i < vlen && v[i] != ';') {
        i++;
    }
    while (i > k && v[i - 1] == ' ') {
        i--;
    }
    *pair = v + k;
    return i - k;
}

enum { CH_SIZE, CH_EXT, CH_DATA, CH_DATA_CR, CH_DATA_LF, CH_TRAILER, CH_DONE };

void httpx_chunk_init(httpx_chunk *c)
{
    memset(c, 0, sizeof(*c));
}

size_t httpx_chunk_feed(httpx_chunk *c, uint8_t *buf, size_t n)
{
    size_t o = 0, i = 0;
    while (i < n && !c->bad && !c->done) {
        uint8_t b = buf[i];
        switch (c->state) {
        case CH_SIZE:
            if (isxdigit(b)) {
                if (c->left >> 56) {
                    c->bad = true;
                    break;
                }
                c->left = c->left * 16 + (uint64_t)(isdigit(b) ? b - '0' : (tolower(b) - 'a' + 10));
                c->digits = true;
            } else if (!c->digits) {
                c->bad = true;
            } else if (b == '\n') {
                c->state = c->left ? CH_DATA : CH_TRAILER;
                c->line = 0;
            } else {
                c->state = CH_EXT;
            }
            i++;
            break;
        case CH_EXT:
            if (b == '\n') {
                c->state = c->left ? CH_DATA : CH_TRAILER;
                c->line = 0;
            }
            i++;
            break;
        case CH_DATA: {
            size_t take = n - i;
            if (take > c->left) {
                take = (size_t)c->left;
            }
            memmove(buf + o, buf + i, take);
            o += take;
            i += take;
            c->left -= take;
            if (!c->left) {
                c->state = CH_DATA_CR;
            }
            break;
        }
        case CH_DATA_CR:
            // CR LF after the data; a bare LF is taken too.
            c->state = b == '\r' ? CH_DATA_LF : CH_SIZE;
            if (b == '\n') {
                c->digits = false;
            } else if (b != '\r') {
                c->bad = true;
            }
            i++;
            break;
        case CH_DATA_LF:
            if (b != '\n') {
                c->bad = true;
            }
            c->state = CH_SIZE;
            c->digits = false;
            i++;
            break;
        case CH_TRAILER:
            if (b == '\n') {
                if (!c->line) {
                    c->done = true;
                    c->state = CH_DONE;
                }
                c->line = 0;
            } else if (b != '\r') {
                c->line++;
            }
            i++;
            break;
        default:
            i = n;
            break;
        }
    }
    return o;
}

static int hexval(char c)
{
    if (c >= '0' && c <= '9') {
        return c - '0';
    }
    c = (char)tolower((unsigned char)c);
    return c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
}

bool httpx_form_to_utf8(const char *in, size_t len, char *out, size_t size)
{
    static const char hex[] = "0123456789ABCDEF";
    size_t o = 0;
    for (size_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)in[i];
        size_t step = 0;
        if (c == '%' && i + 2 < len && hexval(in[i + 1]) >= 0 && hexval(in[i + 2]) >= 0) {
            int v = hexval(in[i + 1]) * 16 + hexval(in[i + 2]);
            if (v >= 0x80) {
                c = (unsigned char)v;
                step = 2;
            }
        }
        if (c >= 0x80) {
            char u[4];
            size_t un = cs_utf8(cs_1252_to_cp(c), u);
            if (o + un * 3 >= size) {
                return false;
            }
            for (size_t k = 0; k < un; k++) {
                out[o++] = '%';
                out[o++] = hex[(unsigned char)u[k] >> 4];
                out[o++] = hex[(unsigned char)u[k] & 15];
            }
            i += step;
            continue;
        }
        if (o + 1 >= size) {
            return false;
        }
        out[o++] = in[i];
    }
    out[o] = 0;
    return true;
}

size_t httpx_header_safe(const char *v, size_t vlen, char *out, size_t size)
{
    size_t n = vlen < size - 1 ? vlen : size - 1;
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)v[i];
        out[i] = c >= ' ' && c < 0x7f ? (char)c : '?';
    }
    out[n] = 0;
    return n;
}

// Days from 1970-01-01 to a date in the proleptic Gregorian calendar.
static int64_t days_from_civil(int64_t y, int m, int d)
{
    y -= m <= 2;
    int64_t era = (y >= 0 ? y : y - 399) / 400;
    int64_t yoe = y - era * 400;
    int64_t doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    int64_t doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + doe - 719468;
}

int httpx_retry_after(const char *v, size_t vlen, int64_t now, int max)
{
    int secs = 60;
    while (v && vlen && (*v == ' ' || *v == '\t')) {
        v++;
        vlen--;
    }
    while (v && vlen && (v[vlen - 1] == ' ' || v[vlen - 1] == '\t' || v[vlen - 1] == '\r')) {
        vlen--;
    }
    if (v && vlen && isdigit((uint8_t)v[0])) {
        int64_t x = 0;
        size_t i = 0;
        for (; i < vlen && isdigit((uint8_t)v[i]) && x < 1000000; i++) {
            x = x * 10 + (v[i] - '0');
        }
        if (i == vlen || x >= 1000000) {
            secs = x > 1000000 ? 1000000 : (int)x;
        }
    } else if (v && vlen && now >= 1577836800) {
        // "Sun, 06 Nov 1994 08:49:37 GMT", "Sunday, 06-Nov-94 08:49:37 GMT"
        // or "Sun Nov  6 08:49:37 1994": the numbers and the month, in
        // whatever order they come.
        static const char months[] = "janfebmaraprmayjunjulaugsepoctnovdec";
        int mon = -1, day = -1, hh = -1, mm = -1, ss = -1;
        long year = -1;
        size_t i = 0;
        while (i < vlen) {
            if (isalpha((uint8_t)v[i])) {
                size_t k = i;
                while (k < vlen && isalpha((uint8_t)v[k])) {
                    k++;
                }
                // Months are three letters; weekdays may be longer.
                for (int m = 0; k - i == 3 && mon < 0 && m < 12; m++) {
                    if (!strncasecmp(v + i, months + m * 3, 3)) {
                        mon = m;
                    }
                }
                i = k;
            } else if (isdigit((uint8_t)v[i])) {
                long x = 0;
                size_t k = i;
                while (k < vlen && isdigit((uint8_t)v[k]) && x < 100000) {
                    x = x * 10 + (v[k] - '0');
                    k++;
                }
                if (k < vlen && v[k] == ':' && hh < 0) {
                    // hh:mm:ss
                    hh = (int)x;
                    long y2 = 0, z = 0;
                    size_t q = k + 1;
                    while (q < vlen && isdigit((uint8_t)v[q])) {
                        y2 = y2 * 10 + (v[q++] - '0');
                    }
                    if (q < vlen && v[q] == ':') {
                        q++;
                        while (q < vlen && isdigit((uint8_t)v[q])) {
                            z = z * 10 + (v[q++] - '0');
                        }
                    }
                    mm = (int)y2;
                    ss = (int)z;
                    k = q;
                } else if (day < 0 && k - i <= 2) {
                    day = (int)x;
                } else if (year < 0) {
                    year = x < 70 ? 2000 + x : x < 100 ? 1900 + x : x;
                }
                i = k;
            } else {
                i++;
            }
        }
        if (mon >= 0 && day >= 1 && day <= 31 && year >= 1970 && hh >= 0 && hh < 24 && mm >= 0 && mm < 60 &&
            ss >= 0 && ss < 61) {
            int64_t t = days_from_civil(year, mon + 1, day) * 86400 + hh * 3600 + mm * 60 + ss;
            int64_t d = t - now;
            secs = d < 1 ? 1 : d > 1000000 ? 1000000 : (int)d;
        }
    }
    if (secs < 1) {
        secs = 1;
    }
    return secs > max ? max : secs;
}

bool httpx_request_raw(const char *head, size_t len, char *ae, size_t aesize)
{
    bool raw = false, full = false;
    size_t n = 0;
    snprintf(ae, aesize, "identity");
    size_t pos = 0, nl, vl;
    const char *name, *val;
    while (httpx_next_header(head, len, &pos, &name, &nl, &val, &vl)) {
        if (httpx_is(name, nl, "x-pollen")) {
            raw = vl == 3 && !strncasecmp(val, "raw", 3);
        } else if (httpx_is(name, nl, "accept-encoding")) {
            // One coding at a time, so none is sent cut short.
            for (size_t i = 0, end; i < vl && !full; i = end + 1) {
                const char *comma = memchr(val + i, ',', vl - i);
                end = comma ? (size_t)(comma - val) : vl;
                size_t a = i, b = end;
                while (a < b && (val[a] == ' ' || val[a] == '\t')) {
                    a++;
                }
                while (b > a && (val[b - 1] == ' ' || val[b - 1] == '\t')) {
                    b--;
                }
                if (a == b) {
                    continue;
                }
                size_t sep = n ? 2 : 0;
                if (n + sep + (b - a) >= aesize) {
                    full = true;
                    break;
                }
                memcpy(ae + n, ", ", sep);
                n += sep;
                n += httpx_header_safe(val + a, b - a, ae + n, aesize - n);
            }
        }
    }
    return raw;
}

bool httpx_redirect_out(const char *to, bool proxy, bool raw, bool same_host)
{
    bool web = !strncmp(to, "http://", 7) || !strncmp(to, "https://", 8);
    return !web || (proxy && (raw || !same_host));
}

int httpx_request_start(char *out, size_t size, bool post, const char *target, size_t tlen, const char *host,
                        bool given, uint16_t port, const char *ua, const char *accept, const char *enc,
                        size_t blen)
{
    int n = snprintf(out, size, "%s %s%.*s HTTP/1.1\r\nHost: %s", post ? "POST" : "GET",
                     target[0] == '/' ? "" : "/", (int)tlen, target, host);
    if (n < 0 || (size_t)n >= size) {
        return -1;
    }
    if (given) {
        n += snprintf(out + n, size - (size_t)n, ":%u", port);
        if ((size_t)n >= size) {
            return -1;
        }
    }
    n += snprintf(out + n, size - (size_t)n,
                  "\r\nUser-Agent: %s\r\nAccept: %s\r\n"
                  "Accept-Language: en-CA,en;q=0.8\r\nAccept-Encoding: %s\r\nConnection: close\r\n", ua, accept,
                  enc);
    if ((size_t)n >= size) {
        return -1;
    }
    if (post) {
        n += snprintf(out + n, size - (size_t)n,
                      "Content-Type: application/x-www-form-urlencoded\r\nContent-Length: %u\r\n", (unsigned)blen);
        if ((size_t)n >= size) {
            return -1;
        }
    }
    return n;
}
