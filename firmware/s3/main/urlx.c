// SPDX-License-Identifier: GPL-3.0-or-later
// See urlx.h.
#include "urlx.h"
#include <ctype.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>

void urlx_split(const char *s, urlx_parts *p)
{
    memset(p, 0, sizeof(*p));
    p->port = -1;
    size_t n = strlen(s), i = 0;
    // Scheme: a letter, then letters, digits, + - ., then ':'.
    if (isalpha((unsigned char)s[0])) {
        size_t j = 1;
        while (isalnum((unsigned char)s[j]) || s[j] == '+' || s[j] == '-' || s[j] == '.') {
            j++;
        }
        if (s[j] == ':') {
            p->scheme_len = j;
            i = j + 1;
        }
    }
    if (s[i] == '/' && s[i + 1] == '/') {
        p->authority = true;
        i += 2;
        size_t a = i;
        while (i < n && s[i] != '/' && s[i] != '?' && s[i] != '#') {
            i++;
        }
        // Drop user:pass@.
        size_t h = a;
        for (size_t k = a; k < i; k++) {
            if (s[k] == '@') {
                h = k + 1;
            }
        }
        size_t hend = i;
        if (s[h] == '[') {
            size_t k = h;
            while (k < i && s[k] != ']') {
                k++;
            }
            hend = k < i ? k + 1 : i;
        } else {
            for (size_t k = h; k < i; k++) {
                if (s[k] == ':') {
                    hend = k;
                    break;
                }
            }
        }
        p->host_off = h;
        p->host_len = hend - h;
        if (hend < i && s[hend] == ':') {
            long port = 0;
            bool digits = hend + 1 < i;
            for (size_t k = hend + 1; k < i; k++) {
                if (!isdigit((unsigned char)s[k]) || port > 65535) {
                    digits = false;
                    break;
                }
                port = port * 10 + (s[k] - '0');
            }
            if (digits && port > 0 && port <= 65535) {
                p->port = (int)port;
            }
        }
    }
    p->path_off = i;
    while (i < n && s[i] != '?' && s[i] != '#') {
        i++;
    }
    p->path_len = i - p->path_off;
    if (s[i] == '?') {
        p->query_off = i;
        while (i < n && s[i] != '#') {
            i++;
        }
        p->query_len = i - p->query_off;
    }
    if (s[i] == '#') {
        p->frag_off = i;
        p->frag_len = n - i;
    }
}

bool urlx_clean(const char *in, size_t len, char *out, size_t size)
{
    while (len && (unsigned char)in[0] <= ' ') {
        in++;
        len--;
    }
    while (len && (unsigned char)in[len - 1] <= ' ') {
        len--;
    }
    static const char hex[] = "0123456789ABCDEF";
    size_t o = 0;
    for (size_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)in[i];
        if (c == '\t' || c == '\r' || c == '\n') {
            continue;
        }
        if (c == '\\') {
            c = '/';
        }
        if (c <= ' ' || c >= 0x7f || c == '"' || c == '<' || c == '>' || c == '`') {
            if (o + 3 >= size) {
                return false;
            }
            out[o++] = '%';
            out[o++] = hex[c >> 4];
            out[o++] = hex[c & 15];
        } else {
            if (o + 1 >= size) {
                return false;
            }
            out[o++] = (char)c;
        }
    }
    out[o] = 0;
    return true;
}

// Appends n bytes of s at *o, lower-cased if lower. False if out is full.
static bool put(char *out, size_t size, size_t *o, const char *s, size_t n, bool lower)
{
    if (*o + n >= size) {
        return false;
    }
    for (size_t i = 0; i < n; i++) {
        out[(*o)++] = lower ? (char)tolower((unsigned char)s[i]) : s[i];
    }
    out[*o] = 0;
    return true;
}

// Appends path with its dot segments taken out (RFC 3986 5.2.4), starting
// at out + start, which must be at a '/' boundary of what's there.
static bool put_path(char *out, size_t size, size_t *o, const char *path, size_t n)
{
    size_t root = *o;
    size_t i = 0;
    while (i < n) {
        // Next segment, with its leading '/'.
        size_t j = i;
        if (path[j] == '/') {
            j++;
        }
        while (j < n && path[j] != '/') {
            j++;
        }
        const char *seg = path + i;
        size_t sl = j - i;
        bool slash = seg[0] == '/';
        const char *name = slash ? seg + 1 : seg;
        size_t nl = slash ? sl - 1 : sl;
        bool last = j >= n;
        if (nl == 1 && name[0] == '.') {
            if (last && !put(out, size, o, "/", 1, false)) {
                return false;
            }
        } else if (nl == 2 && name[0] == '.' && name[1] == '.') {
            // Back up over the last segment written.
            while (*o > root && out[*o - 1] != '/') {
                (*o)--;
            }
            if (*o > root) {
                (*o)--;
            }
            out[*o] = 0;
            if (last && !put(out, size, o, "/", 1, false)) {
                return false;
            }
        } else if (!put(out, size, o, seg, sl, false)) {
            return false;
        }
        i = j;
    }
    return true;
}

static bool put_authority(char *out, size_t size, size_t *o, const char *s, const urlx_parts *p)
{
    if (!put(out, size, o, "//", 2, false) || !put(out, size, o, s + p->host_off, p->host_len, true)) {
        return false;
    }
    if (p->port >= 0) {
        char port[8];
        int n = snprintf(port, sizeof(port), ":%d", p->port);
        return put(out, size, o, port, (size_t)n, false);
    }
    return true;
}

bool urlx_resolve(const char *base, const char *ref_in, char *out, size_t size)
{
    char ref[URLX_MAX];
    if (!urlx_clean(ref_in, strlen(ref_in), ref, sizeof(ref))) {
        return false;
    }
    urlx_parts b, r;
    urlx_split(base, &b);
    urlx_split(ref, &r);
    if (!b.scheme_len) {
        return false;
    }
    size_t o = 0;
    out[0] = 0;
    // A scheme of its own, but "http:page" with the base's scheme and no
    // "//" is taken as relative, as browsers do.
    bool own_scheme = r.scheme_len && (r.authority || r.scheme_len != b.scheme_len ||
                                       strncasecmp(ref, base, r.scheme_len) != 0);
    if (own_scheme) {
        if (!put(out, size, &o, ref, r.scheme_len + 1, true)) {
            return false;
        }
        if (r.authority) {
            if (!put_authority(out, size, &o, ref, &r)) {
                return false;
            }
            if (!r.path_len && !put(out, size, &o, "/", 1, false)) {
                return false;
            }
        }
        if (!put_path(out, size, &o, ref + r.path_off, r.path_len) ||
            !put(out, size, &o, ref + r.query_off, r.query_len, false) ||
            !put(out, size, &o, ref + r.frag_off, r.frag_len, false)) {
            return false;
        }
        return true;
    }
    if (!put(out, size, &o, base, b.scheme_len + 1, true)) {
        return false;
    }
    if (r.authority) {
        if (!put_authority(out, size, &o, ref, &r)) {
            return false;
        }
        size_t start = o;
        if (!put_path(out, size, &o, ref + r.path_off, r.path_len)) {
            return false;
        }
        if (o == start && !put(out, size, &o, "/", 1, false)) {
            return false;
        }
        return put(out, size, &o, ref + r.query_off, r.query_len, false) &&
               put(out, size, &o, ref + r.frag_off, r.frag_len, false);
    }
    if (b.authority && !put_authority(out, size, &o, base, &b)) {
        return false;
    }
    const char *rq = ref + r.query_off;
    size_t rql = r.query_len;
    if (!r.path_len) {
        size_t start = o;
        if (!put(out, size, &o, base + b.path_off, b.path_len, false)) {
            return false;
        }
        if (o == start && b.authority && !put(out, size, &o, "/", 1, false)) {
            return false;
        }
        if (!rql) {
            rq = base + b.query_off;
            rql = b.query_len;
        }
    } else if (ref[r.path_off] == '/') {
        if (!put_path(out, size, &o, ref + r.path_off, r.path_len)) {
            return false;
        }
    } else {
        // Merge: the base's path up to its last '/', then the reference.
        char merged[URLX_MAX];
        size_t m = 0;
        const char *bp = base + b.path_off;
        size_t bl = b.path_len;
        while (bl && bp[bl - 1] != '/') {
            bl--;
        }
        if (!bl && b.authority) {
            merged[m++] = '/';
        }
        if (m + bl + r.path_len >= sizeof(merged)) {
            return false;
        }
        memcpy(merged + m, bp, bl);
        m += bl;
        memcpy(merged + m, ref + r.path_off, r.path_len);
        m += r.path_len;
        if (!put_path(out, size, &o, merged, m)) {
            return false;
        }
    }
    return put(out, size, &o, rq, rql, false) && put(out, size, &o, ref + r.frag_off, r.frag_len, false);
}

static bool scheme_is(const char *s, const urlx_parts *p, const char *name)
{
    return p->scheme_len == strlen(name) && strncasecmp(s, name, p->scheme_len) == 0;
}

bool urlx_target(const char *abs, bool *https, char host[URLX_HOST_MAX + 1], uint16_t *port, bool *port_given,
                 const char **target, size_t *target_len)
{
    urlx_parts p;
    urlx_split(abs, &p);
    bool s = scheme_is(abs, &p, "https");
    if ((!s && !scheme_is(abs, &p, "http")) || !p.authority || !p.host_len || p.host_len > URLX_HOST_MAX) {
        return false;
    }
    for (size_t i = 0; i < p.host_len; i++) {
        host[i] = (char)tolower((unsigned char)abs[p.host_off + i]);
    }
    host[p.host_len] = 0;
    *https = s;
    *port_given = p.port >= 0;
    *port = p.port >= 0 ? (uint16_t)p.port : s ? 443 : 80;
    if (p.path_len || p.query_len) {
        *target = abs + p.path_off;
        *target_len = p.path_len + p.query_len;
        if (!p.path_len) {
            // "?q" alone: the caller sends "/" first.
            return true;
        }
    } else {
        *target = "/";
        *target_len = 1;
    }
    return true;
}

bool urlx_qenc(const char *in, size_t len, char *out, size_t size)
{
    static const char hex[] = "0123456789ABCDEF";
    size_t o = 0;
    for (size_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)in[i];
        if (c <= ' ' || c >= 0x7f || strchr("%&#+\"'<>", c)) {
            if (o + 3 >= size) {
                return false;
            }
            out[o++] = '%';
            out[o++] = hex[c >> 4];
            out[o++] = hex[c & 15];
        } else {
            if (o + 1 >= size) {
                return false;
            }
            out[o++] = (char)c;
        }
    }
    out[o] = 0;
    return true;
}

bool urlx_rewrite(const char *abs, urlx_mode mode, char *out, size_t size)
{
    urlx_parts p;
    urlx_split(abs, &p);
    static const char *const dropped[] = {"javascript", "data", "vbscript", "about", "blob"};
    for (size_t i = 0; i < sizeof(dropped) / sizeof(dropped[0]); i++) {
        if (scheme_is(abs, &p, dropped[i])) {
            return false;
        }
    }
    bool https = scheme_is(abs, &p, "https");
    bool web = (https || scheme_is(abs, &p, "http")) && p.authority && p.host_len;
    if (!web) {
        size_t n = strlen(abs);
        if (n + 1 > size) {
            return false;
        }
        memcpy(out, abs, n + 1);
        return true;
    }
    size_t o = 0;
    if (mode == URLX_GO) {
        if (!put(out, size, &o, "/go?u=", 6, false)) {
            return false;
        }
        if (!urlx_qenc(abs, p.frag_off ? p.frag_off : strlen(abs), out + o, size - o)) {
            return false;
        }
        o += strlen(out + o);
        return put(out, size, &o, abs + p.frag_off, p.frag_len, false);
    }
    if (!put(out, size, &o, "http://", 7, false) || !put(out, size, &o, abs + p.host_off, p.host_len, true)) {
        return false;
    }
    bool mark = https && p.port >= 0 && p.port != 443;
    if (mark && !put(out, size, &o, URLX_TLS_MARK, strlen(URLX_TLS_MARK), false)) {
        return false;
    }
    if (p.port >= 0 && p.port != (https ? 443 : 80)) {
        char port[8];
        int n = snprintf(port, sizeof(port), ":%d", p.port);
        if (!put(out, size, &o, port, (size_t)n, false)) {
            return false;
        }
    }
    if (!p.path_len && !put(out, size, &o, "/", 1, false)) {
        return false;
    }
    return put(out, size, &o, abs + p.path_off, strlen(abs) - p.path_off, false);
}

bool urlx_unmark(const char *in, char *out, size_t size)
{
    urlx_parts p;
    urlx_split(in, &p);
    size_t ml = strlen(URLX_TLS_MARK);
    if (!scheme_is(in, &p, "http") || !p.authority || p.port < 0 || p.host_len <= ml ||
        strncasecmp(in + p.host_off + p.host_len - ml, URLX_TLS_MARK, ml) != 0) {
        return false;
    }
    int n = snprintf(out, size, "https://%.*s:%d%s%s", (int)(p.host_len - ml), in + p.host_off, p.port,
                     p.path_len ? "" : "/", in + p.path_off);
    if (n < 0 || (size_t)n >= size) {
        out[0] = 0;
        return false;
    }
    return true;
}

bool urlx_same_host(const char *a, const char *b)
{
    urlx_parts pa, pb;
    urlx_split(a, &pa);
    urlx_split(b, &pb);
    return pa.host_len && pa.host_len == pb.host_len &&
           strncasecmp(a + pa.host_off, b + pb.host_off, pa.host_len) == 0;
}

bool urlx_from_user(const char *in, char *out, size_t size)
{
    size_t len = strlen(in);
    while (len && (unsigned char)in[0] <= ' ') {
        in++;
        len--;
    }
    while (len && (unsigned char)in[len - 1] <= ' ') {
        len--;
    }
    if (!len) {
        return false;
    }
    char tmp[URLX_MAX];
    if (len >= sizeof(tmp)) {
        return false;
    }
    memcpy(tmp, in, len);
    tmp[len] = 0;
    urlx_parts p;
    urlx_split(tmp, &p);
    if (p.scheme_len && p.authority) {
        return urlx_resolve(tmp, "", out, size);
    }
    char with[URLX_MAX + 8];
    snprintf(with, sizeof(with), "http://%s", tmp);
    return urlx_resolve(with, "", out, size);
}
