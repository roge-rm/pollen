// SPDX-License-Identifier: GPL-3.0-or-later
// File names and paths for the FAT storage. See fatname.h.
#include "fatname.h"
#include <ctype.h>
#include <string.h>

// Bytes in the UTF-8 character starting with c; stray bytes count as one.
static size_t char_len(unsigned char c)
{
    if (c >= 0xf0 && c <= 0xf4) {
        return 4;
    }
    if (c >= 0xe0) {
        return c <= 0xef ? 3 : 1;
    }
    return c >= 0xc2 ? 2 : 1;
}

// UTF-16 units in the n bytes at s.
static size_t units(const char *s, size_t n)
{
    size_t u = 0;
    for (size_t i = 0; i < n;) {
        size_t k = char_len((unsigned char)s[i]);
        u += k == 4 ? 2 : 1;
        i += k;
    }
    return u;
}

static bool is_device(const char *s)
{
    static const char *const names[] = {"CON", "PRN", "AUX", "NUL"};
    size_t n = strcspn(s, ".");
    while (n && s[n - 1] == ' ') {
        n--;
    }
    char b[5];
    if (n < 3 || n > 4) {
        return false;
    }
    for (size_t i = 0; i < n; i++) {
        b[i] = (char)toupper((unsigned char)s[i]);
    }
    b[n] = 0;
    if (n == 3) {
        for (size_t i = 0; i < 4; i++) {
            if (strcmp(b, names[i]) == 0) {
                return true;
            }
        }
        return false;
    }
    return (strncmp(b, "COM", 3) == 0 || strncmp(b, "LPT", 3) == 0) && b[3] >= '1' && b[3] <= '9';
}

static void trim_end(char *s)
{
    size_t n = strlen(s);
    while (n && (s[n - 1] == ' ' || s[n - 1] == '.')) {
        s[--n] = 0;
    }
}

void fat_safe_name(const char *name, char *out, size_t outsz, size_t max_units, bool *cut)
{
    *cut = false;
    if (!outsz) {
        return;
    }
    while (*name == ' ' || *name == '.') {
        name++;
    }
    size_t k = 0;
    for (const char *p = name; *p && k + 1 < outsz; p++) {
        unsigned char c = (unsigned char)*p;
        out[k++] = c < 0x20 || c == 0x7f || strchr("\"*/:<>?\\|", c) ? '_' : (char)c;
    }
    // Don't leave half a character at the end of out.
    size_t i = 0;
    while (i < k) {
        size_t l = char_len((unsigned char)out[i]);
        if (i + l > k) {
            k = i;
            *cut = true;
            break;
        }
        i += l;
    }
    out[k] = 0;
    if (name[k] && k + 1 >= outsz) {
        *cut = true;
    }
    trim_end(out);
    size_t n = strlen(out);
    if (units(out, n) > max_units) {
        *cut = true;
        const char *dot = strrchr(out, '.');
        size_t ext = dot && dot != out && strlen(dot) <= 10 ? strlen(dot) : 0;
        size_t room = max_units > ext ? max_units - ext : 0;
        size_t keep = 0, u = 0;
        while (keep < n - ext) {
            size_t l = char_len((unsigned char)out[keep]);
            size_t cu = l == 4 ? 2 : 1;
            if (u + cu > room || keep + l > n - ext) {
                break;
            }
            u += cu;
            keep += l;
        }
        memmove(out + keep, out + n - ext, ext + 1);
        trim_end(out);
    }
    if (is_device(out)) {
        out[0] = '_';
    }
}

bool fat_path_ok(const char *path)
{
    const char *p = path;
    for (;;) {
        size_t n = strcspn(p, "/");
        if (n == 2 && p[0] == '.' && p[1] == '.') {
            return false;
        }
        if (!p[n]) {
            return true;
        }
        p += n + 1;
    }
}
