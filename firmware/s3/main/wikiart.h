// SPDX-License-Identifier: GPL-3.0-or-later
// Wikipedia articles for the web proxy: readers for the action=parse
// reply (the article's wikitext and its sections, in one call) and for
// the action=query reply with the lead picture and the other languages,
// where each section's text lies, and the pages made from them: the first
// page (picture, infobox lines, lead, contents), a page per section, the
// languages list and the error page. Pure C, host tested.
#ifndef WIKIART_H
#define WIKIART_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "htmlfilter.h"
#include "jsonx.h"
#include "wikipage.h"
#include "wikitext.h"

#define WA_NOOFF UINT32_MAX
#define WA_LINE_MAX 160         // a section's line, UTF-8 HTML
#define WA_SECS_MAX 400
#define WA_LANGS_MAX 32768      // the languages list kept

// realloc as the caller wants it (PSRAM on the device).
typedef void *(*wa_alloc)(void *p, size_t n);

typedef struct {
    uint32_t off;               // where its heading starts in the text, or WA_NOOFF
    uint32_t chars;             // the reply's "byteoffset", which counts characters
    uint16_t index;             // the API's section number
    uint8_t level;              // 2 for ==
    uint8_t toclevel;
    bool empty;                 // no text of its own (wa_mark_empty): not in Previous and Next
    bool hidden;                // empty and no subsection with text: not in the contents either
    char number[12];            // "2.1"
    char line[WA_LINE_MAX];
} wa_sec;

typedef struct {
    jx j;
    wa_alloc grow;
    size_t text_max;
    char title[WP_TITLE_MAX];   // as Wikipedia has it, UTF-8
    char from[WP_TITLE_MAX];    // the title asked for, if it was a redirect
    char *text;                 // wikitext, UTF-8; the caller frees it
    size_t len, cap;
    bool cut;                   // more than text_max came
    bool oom;
    wa_sec *sec;                // sections after the lead; the caller frees it
    int nsec, sec_cap;
    wa_sec cur;
    bool cur_skip;              // from a template ("T-1"): not in the text
    char error[48], info[160];
} wa_article;

void wa_article_init(wa_article *a, wa_alloc grow, size_t text_max);
// After the reply: where each section starts in the text.
void wa_locate(wa_article *a);
// Section k's text: 0 the lead, 1 to nsec the sections, each up to the
// next heading. False if it isn't all in the text (cut).
bool wa_section_text(const wa_article *a, int k, const char **s, size_t *n);
// A section asked for alone (section=N): its bytes up to its first
// subsection.
size_t wa_own_part(const char *s, size_t n);

// The lead picture and other languages (prop=pageimages|langlinks).
typedef struct {
    jx j;
    wa_alloc grow;
    bool missing;
    char thumb[URLX_MAX];       // the picture's address, or ""
    bool has_langs;             // langlinks were in the reply
    char *langs;                // "lang TAB name TAB title LF", UTF-8; the caller frees it
    size_t langs_len, langs_cap;
    int nlangs;
    char cl[WP_LANG_MAX + 1], cn[64], ct[WP_TITLE_MAX];
} wa_query;

void wa_query_init(wa_query *q, wa_alloc grow);

// --- Addresses ---

// https://LANG.wikipedia.org/wiki/Title, with ?pollen_section=k for k > 0.
bool wa_section_url(const char *lang, const char *title, int k, char *out, size_t size);
// The same with ?pollen_full=k: section k (0 the lead) as Wikipedia's HTML.
bool wa_full_url(const char *lang, const char *title, int k, char *out, size_t size);
// The same with ?pollen_langs=1.
bool wa_langs_url(const char *lang, const char *title, char *out, size_t size);
// The same with ?pollen_save=pdb (or txt): the whole article as a file.
bool wa_save_url(const char *lang, const char *title, bool txt, char *out, size_t size);
// A Wikimedia host, whose rate limit Pollen keeps to.
bool wa_wikimedia_host(const char *host);
// "45 seconds", "3 minutes".
void wa_wait_text(int secs, char *out, size_t size);

// --- Pages ---

// Scratch for the converter: work of wt_work_size(the section's length),
// ib for the infobox lines.
typedef struct {
    char *work;
    size_t wsize;
    char *ib;
    size_t ibsize;
} wa_mem;

#define WA_EMPTY_MAX 4096       // longer sections count as having text without a look

// Marks the sections that convert to no text of their own (Notes or
// References with only {{Reflist}}, a heading with only subsections), and
// hides the ones with no subsection that has text. m->work needs
// wt_work_size(WA_EMPTY_MAX); m->ib takes the output.
void wa_mark_empty(wa_article *a, const wp_ctx *c, wa_mem *m);

// Title, lead picture (thumb, an absolute address, or NULL), infobox
// lines, the lead and the contents.
void wa_first_page(const wa_article *a, const wp_ctx *c, const char *thumb, bool captions, wa_mem *m, wp_buf *b);
// Section k (1 to nsec) from its text s, with links to the ones either
// side and the contents.
void wa_section_page(const wa_article *a, int k, const char *s, size_t n, const wp_ctx *c, bool captions,
                     wa_mem *m, wp_buf *b);
// The article's other languages, the ones whose title fits Windows-1252.
void wa_langs_page(const char *title, const char *langs, size_t len, const wp_ctx *c, wp_buf *b);
// A missing article or an API error (error and info from the reply).
void wa_error_page(const char *title, const char *error, const char *info, const wp_ctx *c, wp_buf *b);

// --- Full version: a section as Wikipedia's own HTML, filtered ---

// The class and id names dropped from it: navboxes, references, edit
// links, notices, the infobox and the like.
extern const char *const wa_drop_class[];
extern const char *const wa_drop_id[];

#define WA_FULL_SLACK 16384     // room kept in the page for the filter's closing tags and the links after

// Reads the action=parse&prop=text reply, its HTML through the filter
// into the page.
typedef struct {
    jx j;
    hf *f;
    wp_buf *b;
    bool any;                   // HTML came
    bool cut;                   // the page filled up and the rest was dropped
    char error[48], info[160];
    char url[URLX_MAX];         // the article's, which links are resolved against
} wa_full;

// The link back to the article, then sets up x and f for section k of
// a, the HTML going into b after it. pictures and width as for P12.
void wa_full_start(wa_full *x, hf *f, const wa_article *a, int k, const wp_ctx *c, bool pictures, int width,
                   wp_buf *b);
// After the reply: closes the filter's tags and adds the links.
void wa_full_end(wa_full *x, const wa_article *a, int k, const wp_ctx *c);

#endif
