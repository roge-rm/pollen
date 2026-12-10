// SPDX-License-Identifier: GPL-3.0-or-later
// See cmdargs.h.
#include "cmdargs.h"
#include <stddef.h>

static bool space(char c) { return c == ' ' || c == '\t'; }

int cmdargs_split(char *line, char **argv, bool *quoted, int max)
{
    int n = 0;
    char *p = line;
    for (;;) {
        while (space(*p)) {
            p++;
        }
        if (!*p) {
            return n;
        }
        if (n == max) {
            return -1;
        }
        bool q = *p == '"';
        char *word = q ? ++p : p;
        if (q) {
            while (*p && *p != '"') {
                p++;
            }
            if (!*p) {
                return -1;
            }
            // The closing quote must end the word.
            if (p[1] && !space(p[1])) {
                return -1;
            }
        } else {
            while (*p && !space(*p) && *p != '"') {
                p++;
            }
            if (*p == '"') {
                return -1;
            }
        }
        if (quoted) {
            quoted[n] = q;
        }
        argv[n++] = word;
        if (*p) {
            *p++ = 0;
        }
    }
}
