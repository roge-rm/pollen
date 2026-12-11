// SPDX-License-Identifier: GPL-3.0-or-later
// The pure parts of the web pages (webform.h).
#include <string.h>
#include <strings.h>
#include <ctype.h>
#include "webform.h"
#include "fatname.h"

// Bytes in the UTF-8 character that starts with c (1 for a stray byte).
static size_t utf8_len(unsigned char c)
{
    if (c >= 0xf0 && c < 0xf8) {
        return 4;
    }
    if (c >= 0xe0) {
        return c < 0xf0 ? 3 : 1;
    }
    if (c >= 0xc0) {
        return 2;
    }
    return 1;
}

size_t web_escape(const char *in, char *out, size_t size)
{
    if (!size) {
        return 0;
    }
    size_t o = 0;
    for (size_t i = 0; in[i];) {
        const char *rep = NULL;
        switch (in[i]) {
        case '&': rep = "&amp;"; break;
        case '<': rep = "&lt;"; break;
        case '>': rep = "&gt;"; break;
        case '"': rep = "&quot;"; break;
        case '\'': rep = "&#39;"; break;
        }
        if (rep) {
            size_t n = strlen(rep);
            if (o + n >= size) {
                break;
            }
            memcpy(out + o, rep, n);
            o += n;
            i++;
            continue;
        }
        size_t n = utf8_len((unsigned char)in[i]);
        // A character cut short by the string's end is copied as far as it goes.
        size_t have = strnlen(in + i, n);
        if (o + have >= size) {
            break;
        }
        memcpy(out + o, in + i, have);
        o += have;
        i += have;
    }
    out[o] = 0;
    return o;
}

size_t web_url_encode(const char *in, char *out, size_t size)
{
    static const char hexd[] = "0123456789ABCDEF";
    if (!size) {
        return 0;
    }
    size_t o = 0;
    for (; *in; in++) {
        unsigned char c = (unsigned char)*in;
        if (isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') {
            if (o + 1 >= size) {
                break;
            }
            out[o++] = (char)c;
        } else {
            if (o + 3 >= size) {
                break;
            }
            out[o++] = '%';
            out[o++] = hexd[c >> 4];
            out[o++] = hexd[c & 15];
        }
    }
    out[o] = 0;
    return o;
}

static int hexval(char c)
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

bool web_url_decode(const char *in, size_t len, char *out, size_t size)
{
    size_t o = 0;
    for (size_t i = 0; i < len; i++) {
        int c = (unsigned char)in[i];
        if (c == '+') {
            c = ' ';
        } else if (c == '%') {
            if (i + 2 >= len) {
                return false;
            }
            int hi = hexval(in[i + 1]), lo = hexval(in[i + 2]);
            if (hi < 0 || lo < 0) {
                return false;
            }
            c = hi * 16 + lo;
            i += 2;
        }
        if (c == 0 || o + 1 >= size) {
            return false;
        }
        out[o++] = (char)c;
    }
    if (!size) {
        return false;
    }
    out[o] = 0;
    return true;
}

bool web_form_get(const char *form, const char *key, char *out, size_t size)
{
    size_t klen = strlen(key);
    const char *p = form;
    while (*p) {
        size_t n = strcspn(p, "&");
        if (n > klen && strncmp(p, key, klen) == 0 && p[klen] == '=') {
            return web_url_decode(p + klen + 1, n - klen - 1, out, size);
        }
        if (n == klen && strncmp(p, key, klen) == 0) {
            // "key" with no = is an empty value.
            if (!size) {
                return false;
            }
            out[0] = 0;
            return true;
        }
        p += n;
        if (*p) {
            p++;
        }
    }
    return false;
}

bool web_name_ok(const char *name)
{
    size_t n = strlen(name);
    if (n == 0 || n > 255 || name[0] == '.') {
        return false;
    }
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)name[i];
        if (c < 0x20 || c == 0x7f || c == '/' || c == '\\') {
            return false;
        }
    }
    return true;
}

bool web_upload_name(const char *filename, char *out, size_t size, size_t max_units)
{
    const char *base = filename;
    for (const char *p = filename; *p; p++) {
        if (*p == '/' || *p == '\\') {
            base = p + 1;
        }
    }
    bool cut;
    fat_safe_name(base, out, size, max_units, &cut);
    return web_name_ok(out);
}

bool web_pass_valid(const char *pass)
{
    size_t n = strlen(pass);
    if (n < WEB_PASS_MIN || n > WEB_PASS_MAX) {
        return false;
    }
    for (size_t i = 0; i < n; i++) {
        if (pass[i] < ' ' || pass[i] > '~') {
            return false;
        }
    }
    return true;
}

bool web_same(const char *a, const char *b)
{
    size_t la = strlen(a), lb = strlen(b);
    size_t n = la > lb ? la : lb;
    unsigned diff = la != lb;
    for (size_t i = 0; i < n; i++) {
        unsigned char ca = i < la ? (unsigned char)a[i] : 0;
        unsigned char cb = i < lb ? (unsigned char)b[i] : 0;
        diff |= ca ^ cb;
    }
    return diff == 0;
}

static int b64val(char c)
{
    if (c >= 'A' && c <= 'Z') {
        return c - 'A';
    }
    if (c >= 'a' && c <= 'z') {
        return c - 'a' + 26;
    }
    if (c >= '0' && c <= '9') {
        return c - '0' + 52;
    }
    if (c == '+') {
        return 62;
    }
    if (c == '/') {
        return 63;
    }
    return -1;
}

bool web_basic_auth(const char *header, const char *user, const char *pass)
{
    while (*header == ' ') {
        header++;
    }
    if (strncasecmp(header, "Basic ", 6) != 0) {
        return false;
    }
    header += 6;
    while (*header == ' ') {
        header++;
    }
    // user:pass decoded; a password is at most 64 characters.
    char buf[WEB_PASS_MAX + 40];
    size_t o = 0;
    unsigned acc = 0;
    int bits = 0;
    for (; *header && *header != '=' && *header != ' '; header++) {
        int v = b64val(*header);
        if (v < 0) {
            return false;
        }
        acc = (acc << 6) | (unsigned)v;
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            char c = (char)((acc >> bits) & 0xff);
            if (c == 0 || o + 1 >= sizeof(buf)) {
                return false;
            }
            buf[o++] = c;
        }
    }
    buf[o] = 0;
    char *colon = strchr(buf, ':');
    bool ok = false;
    if (colon) {
        *colon = 0;
        // Both compared, so the time doesn't say which was wrong.
        bool u = web_same(buf, user);
        bool p = web_same(colon + 1, pass);
        ok = u && p;
    }
    memset(buf, 0, sizeof(buf));
    return ok;
}

bool web_host_ok(const char *host, const char *station_ip)
{
    size_t n = strlen(host);
    if (n > 3 && strcmp(host + n - 3, ":80") == 0) {
        n -= 3;
    }
    static const char *const names[] = {"192.168.250.1", "192.168.251.1", "pollen.local"};
    for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
        if (strlen(names[i]) == n && strncasecmp(host, names[i], n) == 0) {
            return true;
        }
    }
    return station_ip && station_ip[0] && strlen(station_ip) == n && strncmp(host, station_ip, n) == 0;
}

// --- multipart/form-data ---

enum {
    MP_DATA,        // looking for the delimiter; data if in a part
    MP_AFTER,       // after a delimiter: -- or padding then CR LF
    MP_DASH,        // one - seen
    MP_LF,          // CR seen, LF next
    MP_HEADERS,
    MP_DONE,
    MP_ERROR,
};

// Copies a Content-Disposition parameter value (quoted or not) to out,
// cut to fit. Returns where it ended.
static const char *param_value(const char *p, char *out, size_t size)
{
    size_t o = 0;
    if (*p == '"') {
        p++;
        while (*p && *p != '"') {
            if (*p == '\\' && p[1]) {
                p++;
            }
            if (o + 1 < size) {
                out[o++] = *p;
            }
            p++;
        }
        if (*p == '"') {
            p++;
        }
    } else {
        while (*p && *p != ';' && *p != ' ' && *p != '\t') {
            if (o + 1 < size) {
                out[o++] = *p;
            }
            p++;
        }
    }
    out[o] = 0;
    return p;
}

// The part's headers, ending in a blank line: the field name and file name
// from Content-Disposition.
static bool mp_headers(web_mp *m)
{
    m->hdr[m->hlen] = 0;
    m->field[0] = 0;
    bool file = false;
    m->filename[0] = 0;
    for (char *line = m->hdr; *line;) {
        char *end = strstr(line, "\r\n");
        if (!end) {
            break;
        }
        *end = 0;
        if (strncasecmp(line, "Content-Disposition:", 20) == 0) {
            const char *p = line + 20;
            while (*p) {
                while (*p == ' ' || *p == '\t' || *p == ';') {
                    p++;
                }
                const char *key = p;
                while (*p && *p != '=' && *p != ';') {
                    p++;
                }
                size_t klen = (size_t)(p - key);
                if (*p != '=') {
                    continue;   // "form-data", or a parameter with no value
                }
                p++;
                char tmp[2];
                if (klen == 4 && strncasecmp(key, "name", 4) == 0) {
                    p = param_value(p, m->field, sizeof(m->field));
                } else if (klen == 8 && strncasecmp(key, "filename", 8) == 0) {
                    p = param_value(p, m->filename, sizeof(m->filename));
                    file = true;
                } else {
                    p = param_value(p, tmp, sizeof(tmp));
                }
            }
        }
        line = end + 2;
    }
    m->in_part = true;
    return m->ops->part_begin(m->user, m->field, file ? m->filename : NULL);
}

bool web_mp_init(web_mp *m, const char *content_type, const web_mp_ops *ops, void *user)
{
    memset(m, 0, sizeof(*m));
    m->ops = ops;
    m->user = user;
    while (*content_type == ' ') {
        content_type++;
    }
    if (strncasecmp(content_type, "multipart/form-data", 19) != 0) {
        return false;
    }
    const char *p = content_type + 19;
    const char *b = NULL;
    while ((p = strchr(p, ';'))) {
        p++;
        while (*p == ' ' || *p == '\t') {
            p++;
        }
        if (strncasecmp(p, "boundary=", 9) == 0) {
            b = p + 9;
            break;
        }
    }
    if (!b) {
        return false;
    }
    char bound[WEB_MP_BOUNDARY_MAX + 2];
    if (*b == '"') {
        size_t n = strcspn(b + 1, "\"");
        if (b[1 + n] != '"' || n > WEB_MP_BOUNDARY_MAX) {
            return false;
        }
        memcpy(bound, b + 1, n);
        bound[n] = 0;
    } else {
        size_t n = strcspn(b, "; \t");
        if (n > WEB_MP_BOUNDARY_MAX) {
            return false;
        }
        memcpy(bound, b, n);
        bound[n] = 0;
    }
    size_t n = strlen(bound);
    if (n == 0) {
        return false;
    }
    for (size_t i = 0; i < n; i++) {
        if ((unsigned char)bound[i] < 0x20 || bound[i] == 0x7f) {
            return false;
        }
    }
    memcpy(m->delim, "\r\n--", 4);
    memcpy(m->delim + 4, bound, n);
    m->dlen = n + 4;
    m->state = MP_DATA;
    // The first delimiter may open the body with no CR LF before it.
    m->match = 2;
    return true;
}

static bool mp_emit(web_mp *m, const uint8_t *data, size_t n)
{
    if (!n || !m->in_part) {
        return true;
    }
    return m->ops->part_data(m->user, data, n);
}

web_mp_result web_mp_feed(web_mp *m, const uint8_t *data, size_t n)
{
    size_t i = 0;
    while (i < n && m->state != MP_DONE && m->state != MP_ERROR) {
        if (m->state == MP_DATA) {
            // The delimiter has no CR past its first byte, so after a
            // mismatch only the byte that broke it can start a new one.
            size_t run = i;
            while (i < n) {
                if ((char)data[i] == m->delim[m->match]) {
                    if (m->match == 0 && !mp_emit(m, data + run, i - run)) {
                        m->state = MP_ERROR;
                        break;
                    }
                    m->match++;
                    i++;
                    run = i;
                    if (m->match == m->dlen) {
                        m->match = 0;
                        if (m->in_part) {
                            m->in_part = false;
                            if (!m->ops->part_end(m->user)) {
                                m->state = MP_ERROR;
                                break;
                            }
                        }
                        m->state = MP_AFTER;
                        break;
                    }
                } else if (m->match > 0) {
                    if (!mp_emit(m, (const uint8_t *)m->delim, m->match)) {
                        m->state = MP_ERROR;
                        break;
                    }
                    m->match = 0;
                    run = i;
                } else {
                    i++;
                }
            }
            if (m->state == MP_DATA && m->match == 0 && !mp_emit(m, data + run, i - run)) {
                m->state = MP_ERROR;
            }
            continue;
        }
        char c = (char)data[i++];
        switch (m->state) {
        case MP_AFTER:
            if (c == '-') {
                m->state = MP_DASH;
            } else if (c == '\r') {
                m->state = MP_LF;
            } else if (c != ' ' && c != '\t') {
                m->state = MP_ERROR;
            }
            break;
        case MP_DASH:
            m->state = c == '-' ? MP_DONE : MP_ERROR;
            break;
        case MP_LF:
            m->state = c == '\n' ? MP_HEADERS : MP_ERROR;
            m->hlen = 0;
            break;
        case MP_HEADERS:
            if (m->hlen + 1 >= sizeof(m->hdr)) {
                m->state = MP_ERROR;
                break;
            }
            m->hdr[m->hlen++] = c;
            if ((m->hlen == 2 && memcmp(m->hdr, "\r\n", 2) == 0) ||
                (m->hlen >= 4 && memcmp(m->hdr + m->hlen - 4, "\r\n\r\n", 4) == 0)) {
                m->state = mp_headers(m) ? MP_DATA : MP_ERROR;
                m->match = 0;
            }
            break;
        }
    }
    if (m->state == MP_DONE) {
        return WEB_MP_DONE;
    }
    return m->state == MP_ERROR ? WEB_MP_ERROR : WEB_MP_MORE;
}
