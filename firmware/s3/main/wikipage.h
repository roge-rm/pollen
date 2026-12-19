// SPDX-License-Identifier: GPL-3.0-or-later
// Wikipedia mode for the web proxy: which Wikipedia addresses Pollen
// answers itself, readers for the API replies it asks for (jsonx.h), and
// the small pages it makes from them: the portal, the day's feed, search
// results and history. Pages are plain HTML in Windows-1252 with links
// that come back through Pollen in either mode (urlx.h). Ideas and API
// calls from WikiReader (https://github.com/nsh07/WikiReader). Pure C,
// host tested.
#ifndef WIKIPAGE_H
#define WIKIPAGE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "jsonx.h"
#include "urlx.h"

#define WP_LANG_MAX 15
#define WP_TITLE_MAX 256        // UTF-8; Wikipedia's titles are 255 bytes at most
#define WP_WORDS_MAX 256        // search words, UTF-8
#define WP_HIST_MAX 50
#define WP_HIST_SAVE_MAX 3072   // history in NVS, oldest dropped past this

// Languages offered on the portal: ones whose text fits Windows-1252.
typedef struct {
    const char *code;
    const char *name;           // in Windows-1252
} wp_lang;

extern const wp_lang wp_langs[];
extern const int wp_nlangs;

// A Wikipedia language code as it appears in a host name: a-z and '-',
// 2 to 12 long, not "www".
bool wp_lang_valid(const char *code, size_t len);
bool wp_lang_listed(const char *code);

// --- Addresses ---

typedef enum {
    WR_NONE,        // not ours: fetched as any other page
    WR_PORTAL,      // www.wikipedia.org
    WR_HISTORY,
    WR_FEED,        // xx.wikipedia.org/ and /wiki/ with no title
    WR_SEARCH,
    WR_RANDOM,
    WR_ARTICLE,     // /wiki/Title; the main page is found by the caller
} wr_kind;

typedef struct {
    wr_kind kind;
    char lang[WP_LANG_MAX + 1];     // "" on www: the caller's last one
    char text[WP_TITLE_MAX];        // WR_ARTICLE: title, WR_SEARCH: words, UTF-8
    bool fulltext;                  // WR_SEARCH: list results even for an exact title
    int section;                    // WR_ARTICLE: 0 for the first page, else ?pollen_section=N or ?pollen_full=N
    bool full;                      // WR_ARTICLE: ?pollen_full=N, section N as Wikipedia's HTML
    bool langs;                     // WR_ARTICLE: ?pollen_langs, its other languages
    char save;                      // WR_ARTICLE: ?pollen_save=pdb ('p') or txt ('t'), the whole article as a file
    bool clear;                     // WR_HISTORY: clear it first
    char set_lang[WP_LANG_MAX + 1]; // WR_PORTAL: language chosen, or ""
} wp_route;

// What an absolute http or https address is to Wikipedia mode. Titles
// have '_' as spaces. Query text taken as UTF-8 when it is valid UTF-8,
// else as Windows-1252 typed on the PDA. An article address with any query
// but ?pollen_section=N, ?pollen_full=N, ?pollen_langs=1 or ?pollen_save=pdb|txt
// isn't ours.
void wp_route_url(const char *url, wp_route *r);

// Title as Wikipedia writes it: '_' for ' ', the first letter not changed.
// Equal if the titles are, with '_' and ' ' the same.
bool wp_same_title(const char *a, const char *b);

// https://LANG.wikipedia.org/wiki/Title, encoded. False if it doesn't fit.
bool wp_article_url(const char *lang, const char *title, size_t tlen, char *out, size_t size);

// --- Pages ---

// Where a page's body goes, and its title. The last WP_RESERVE bytes are
// kept for the closing tags, so a page cut short is still well formed.
#define WP_RESERVE 64

typedef struct {
    char *buf;
    size_t size, len;
    bool full;
    char title[128];            // Windows-1252, not escaped
} wp_buf;

void wp_buf_init(wp_buf *b, char *buf, size_t size);

typedef struct {
    urlx_mode mode;
    const char *lang;           // the language the page is for
} wp_ctx;

// The portal: search, today's feed, random, history and the languages.
// note (Windows-1252 HTML), if not NULL, goes under the links.
void wp_portal_page(const wp_ctx *c, const char *note, wp_buf *b);

// The day's featured feed, read from api/rest_v1/feed/featured/Y/M/D.
typedef struct {
    char title[WP_TITLE_MAX], norm[WP_TITLE_MAX];
} wp_item;

#define WP_READ_MAX 10
#define WP_NEWS_MAX 5
#define WP_NEWS_LEN 2048
#define WP_DAY_MAX 5
#define WP_DAY_LEN 640
#define WP_EXTRACT_LEN 1536

typedef struct {
    bool has_year;
    long year;                  // below 0 for BC
    char text[WP_DAY_LEN];
    size_t text_len;
    int npages;
    wp_item page[2];
} wp_day;

typedef struct {
    jx j;
    wp_item tfa;
    char extract[WP_EXTRACT_LEN];
    size_t extract_len;
    int nread;
    wp_item read[WP_READ_MAX];
    int nnews;
    char news[WP_NEWS_MAX][WP_NEWS_LEN];
    size_t news_len[WP_NEWS_MAX];
    int nday;
    wp_day day[WP_DAY_MAX];
} wp_feed;

void wp_feed_init(wp_feed *f);
// Nothing worth a page came: no article of the day, trending, news or
// days.
bool wp_feed_empty(const wp_feed *f);
// date is how the page names the day, like "19 December 2026".
void wp_feed_page(const wp_feed *f, const wp_ctx *c, const char *date, wp_buf *b);

// A search reply (generator=search with gsrprop=snippet).
#define WP_RESULTS_MAX 20
#define WP_SNIPPET_LEN 512

typedef struct {
    long index;                 // the result's rank
    char title[WP_TITLE_MAX];
    char snippet[WP_SNIPPET_LEN];
    size_t snippet_len;
} wp_result;

typedef struct {
    jx j;
    int n;
    wp_result r[WP_RESULTS_MAX];
    char error[160];
} wp_search;

void wp_search_init(wp_search *s);
// Results in Wikipedia's order. words in UTF-8.
void wp_search_page(const wp_search *s, const wp_ctx *c, const char *words, wp_buf *b);

// A wiki's namespace names other than the main one, for the titles that
// aren't articles: names and aliases (Category, Kategorie, Image...),
// each ended by '\n'. A full list is cut; English names always apply.
#define WP_NS_MAX 768

typedef struct {
    size_t len;
    char names[WP_NS_MAX];
} wp_ns;

// Whether title (spaces or '_') is in the main namespace: its text before
// the first ':' isn't an English namespace name (Talk, User, File,
// Category, "X talk"...), nor one in ns (NULL for none). The first
// letter and the case of the rest don't matter. "Avengers: Doomsday" is
// an article.
bool wp_title_is_article(const char *title, const wp_ns *ns);

// The first page of an action=query reply (titles=, generator=random)
// and siteinfo's main page and namespaces (siprop=general|namespaces|
// namespacealiases, formatversion=2).
typedef struct {
    jx j;
    wp_ns ns;
    int ns_id;                  // the id of the namespace or alias being read
    bool any;                   // a page came
    bool missing;               // missing or invalid
    char title[WP_TITLE_MAX];
    char mainpage[WP_TITLE_MAX];
    char error[160];
} wp_query;

void wp_query_init(wp_query *q);

// The last titles opened, newest first.
typedef struct {
    char lang[WP_LANG_MAX + 1];
    char title[WP_TITLE_MAX];
} wp_hist_item;

typedef struct {
    int n;
    wp_hist_item it[WP_HIST_MAX];
} wp_hist;

// Puts it first, taking out the same title in the same language. '_' in
// the title is saved as a space. False if it was first already.
bool wp_hist_add(wp_hist *h, const char *lang, const char *title);
// "lang TAB title LF" lines, newest first, dropping the oldest past size.
size_t wp_hist_save(const wp_hist *h, char *out, size_t size);
// What wp_hist_save wrote; bad lines are skipped.
void wp_hist_load(wp_hist *h, const char *in, size_t len);
void wp_hist_page(const wp_hist *h, const wp_ctx *c, wp_buf *b);

// A page's whole HTML around its body: title (Windows-1252) escaped here.
// Returns the length; cut to fit size.
size_t wp_wrap(char *out, size_t size, const char *title, const char *body, size_t body_len);

// --- Output for the article pages (wikiart.h, wikitext.h) ---

// Raw HTML, cut once the buffer is full (wp_buf.full).
void wp_put(wp_buf *b, const char *s, size_t n);
void wp_puts(wp_buf *b, const char *s);
// Closing tags, into the reserve if need be.
void wp_put_end(wp_buf *b, const char *s);
// Windows-1252 text, escaped.
void wp_put_esc(wp_buf *b, const char *s, size_t n);
void wp_put_cp(wp_buf *b, uint32_t cp);
// UTF-8 text as Windows-1252, escaped.
void wp_put_utf8(wp_buf *b, const char *s, size_t n);
// <a href="..."> for an absolute address, rewritten for the mode.
void wp_put_href(wp_buf *b, const wp_ctx *c, const char *abs);
// A link to an article in c->lang with UTF-8 text.
void wp_put_article(wp_buf *b, const wp_ctx *c, const char *title, size_t tlen, const char *text, size_t text_len);
// HTML from the API (a section's line) as text, with b and i kept.
void wp_put_html(wp_buf *b, const char *s, size_t n);
// The search box and the Today, Random, History and Languages links.
void wp_put_nav(wp_buf *b, const wp_ctx *c);
// UTF-8 to Windows-1252, not escaped, cut to fit.
void wp_to_1252(const char *s, size_t n, char *out, size_t size);

#endif
