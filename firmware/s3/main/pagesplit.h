// SPDX-License-Identifier: GPL-3.0-or-later
// Splits the filter's output (htmlfilter.h) into parts of at most a given
// size, at a block boundary where it can: after a paragraph, heading, list
// item, table row or line break, best outside tables and forms. Tags open
// at a split are closed at the end of one part and opened again at the
// start of the next. Pure C, host tested.
#ifndef PAGESPLIT_H
#define PAGESPLIT_H

#include <stdbool.h>
#include <stddef.h>

#define PS_STACK 32
#define PS_PRE_MAX 4096
#define PS_POST_MAX 512

typedef struct {
    size_t off, len;    // the start tag in html (a form with its hidden fields)
    char name[12];
} ps_open;

typedef struct {
    const char *html;
    size_t len, limit, pos;
    ps_open stack[PS_STACK];
    int depth;
} ps_iter;

typedef struct {
    size_t start, end;      // this part of html
    char pre[PS_PRE_MAX];   // tags to open before it
    size_t pre_len;
    char post[PS_POST_MAX]; // tags to close after it
    size_t post_len;
} ps_part;

// limit is the most bytes a part may have, pre and post included.
void ps_init(ps_iter *it, const char *html, size_t len, size_t limit);
// The next part, false when there are no more.
bool ps_next(ps_iter *it, ps_part *part);

// One part as a whole page into out: the title (Windows-1252, escaped
// here), the part with its pre and post, and at the bottom "Part n of
// total" with Previous and Next links to link_base + "&n=N" (n from 1).
// go adds a link to the /go page; cut_kb, if not 0, adds a note on the
// last part that the page was cut short at that size. Returns the length,
// cut to fit size.
size_t ps_page(char *out, size_t size, const char *title, const char *html, const ps_part *p, int n, int total,
               const char *link_base, bool go, int cut_kb);

#endif
