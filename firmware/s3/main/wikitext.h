// SPDX-License-Identifier: GPL-3.0-or-later
// Wikitext to the plain HTML the web proxy sends (P12), in Windows-1252:
// headings, paragraphs, bold and italic, lists, links, simple tables and a
// short list of inline templates; references, comments, files, categories
// and other templates dropped. Works on one section in memory with a
// scratch buffer from the caller and little stack. Pure C, host tested.
#ifndef WIKITEXT_H
#define WIKITEXT_H

#include <stdbool.h>
#include <stddef.h>
#include "wikipage.h"

#define WT_INFOBOX_LINES 12     // "Label: value" lines from the infobox
#define WT_DEPTH 8              // templates nested deeper are dropped
#define WT_TABLE_COLS 6         // wider tables are flattened

typedef struct {
    const wp_ctx *c;            // links in c->lang, rewritten for c->mode
    bool captions;              // pictures off: thumbnail captions kept as text
} wt_opts;

// Scratch needed for n bytes of wikitext.
size_t wt_work_size(size_t n);

// Converts n bytes of UTF-8 wikitext, appending the HTML to out. With ib
// not NULL the first infobox goes there as "Label: value" lines, else it is
// dropped. Input past what work holds is cut.
void wt_convert(const char *src, size_t n, const wt_opts *o, char *work, size_t wsize, wp_buf *out, wp_buf *ib);

// <math> source as text: simple LaTeX (^2, \frac{1}{2}, \times, \pm,
// \cdot, \le, \mu and the like) as UTF-8. False, out undefined, for
// anything else.
bool wt_math(const char *s, size_t n, char *out, size_t size);

#endif
