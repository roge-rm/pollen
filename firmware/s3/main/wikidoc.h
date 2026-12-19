// SPDX-License-Identifier: GPL-3.0-or-later
// A whole Wikipedia article as plain text for a Doc reader or a text
// file, in Windows-1252 with LF line ends: the title, the lead, the
// infobox lines, then each section under its heading (level 2 in upper
// case), paragraphs apart by a blank line, list items with "- " or
// "1. ", table rows as "cell, cell" lines, links as their text and no
// pictures. The text comes from the converter's HTML (wikitext.h), whose
// few tags are known. One bookmark per section. Pure C, host tested.
#ifndef WIKIDOC_H
#define WIKIDOC_H

#include <stdbool.h>
#include <stddef.h>
#include "palmdoc.h"
#include "wikiart.h"

#define WD_TEXT_MAX (512 * 1024)    // the text kept, then cut with a note
#define WD_SLACK 512                // room past the cut for the closing notes
#define WD_MARKS_MAX 400
#define WD_LIST_DEPTH 8

typedef struct {
    char *buf;                  // the text, Windows-1252, LF; not NUL ended
    size_t len, max, cap;       // max: where it is cut, cap: with the slack
    bool cut;
    pd_mark *marks;
    int nmarks, marks_max;
    // The HTML reader's state.
    int nl;                     // line ends at the end of buf
    bool sp;                    // a space is due before the next text
    bool upper;                 // in a level 2 heading
    bool pre;
    int depth;                  // lists
    char kind[WD_LIST_DEPTH];   // 'u' or 'o'
    int num[WD_LIST_DEPTH];
    bool row_text, sep;         // table row: text came, ", " is due
} wd_doc;

// buf of size bytes (WD_TEXT_MAX + WD_SLACK for a whole article), marks
// for marks_max bookmarks (may be NULL).
void wd_init(wd_doc *d, char *buf, size_t size, pd_mark *marks, int marks_max);
// The title (UTF-8) as the first line.
void wd_title(wd_doc *d, const char *title);
// The converter's HTML (Windows-1252) as text.
void wd_html(wd_doc *d, const char *html, size_t n);
// A bookmark here, named from a section line (UTF-8 HTML), after a blank line.
void wd_mark(wd_doc *d, const char *line);
// A paragraph of plain Windows-1252 text, written even past the cut.
void wd_note(wd_doc *d, const char *text);
// Ends the text, with a note if it was cut.
void wd_end(wd_doc *d);

// The converter's memory: work and ib as wa_mem, html for one section's
// HTML (2n + 32 KB is plenty for n bytes of wikitext).
typedef struct {
    wa_mem m;
    char *html;
    size_t hsize;
} wd_mem;

// Section k (0 the lead, with the infobox lines after it) from its
// wikitext s.
void wd_section(wd_doc *d, int k, const char *s, size_t n, const wp_ctx *c, wd_mem *m);

// A section not in a->text (past the cut): its own text, up to its first
// subsection. False to stop.
typedef bool (*wd_fetch)(void *user, const wa_article *a, int k, const char **s, size_t *n);

// The whole article: title, every section that isn't hidden, a bookmark
// for each. fetch may be NULL. False if a fetch failed; the text then ends
// with a note.
bool wd_article(wd_doc *d, const wa_article *a, const wp_ctx *c, wd_mem *m, wd_fetch fetch, void *user);

// The text with CRLF line ends: its size, and the next piece from *pos
// into out (size 2 or more), returning the bytes written, 0 at the end.
size_t wd_crlf_size(const wd_doc *d);
size_t wd_crlf_next(const wd_doc *d, size_t *pos, char *out, size_t size);

// A file name for the article: ASCII letters, digits, '-' and '_', base
// cut to WD_FILE_BASE, then ext (".pdb"). "Article" if nothing is left.
#define WD_FILE_BASE 24
void wd_file_name(const char *title, const char *ext, char *out, size_t size);
// The database name: the title in Windows-1252, at most PD_NAME_MAX bytes;
// a longer one is cut to 26 and ends with "~" and 4 hex digits of a hash
// of the whole title.
void wd_db_name(const char *title, char out[PD_NAME_MAX + 1]);

#endif
