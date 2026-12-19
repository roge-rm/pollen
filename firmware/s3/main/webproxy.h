// SPDX-License-Identifier: GPL-3.0-or-later
// Web proxy for old browsers: Pollen fetches pages itself, HTTPS included,
// and turns them into plain old HTML a Palm browser can show
// (htmlfilter.h), in Windows-1252, split into parts of webproxy_page_kb().
//
// Two ways in, same code behind both:
// - An HTTP proxy on port 8080 of the PPP interface only, never Wi-Fi.
//   Cookies pass through, without Secure and Domain.
// - http://192.168.250.1/go on the web server (web.c): a URL box and a
//   search box, and links that come back to /go?u=URL. No cookies.
// Parts of a long page come from /go?p=ID&n=N in both modes, kept for the
// last 4 pages in PSRAM.
//
// An http:// address is tried over HTTPS first, then plain HTTP if port
// 443 refuses or doesn't answer in 5 s; such hosts are remembered (64 of
// them). TLS comes from tls.h, always verified. Redirects are followed
// here (5 at most); in proxy mode one to another host goes back to the
// browser, so its cookies and address stay right. JPEG, PNG and GIF
// pictures become small dithered GIFs (picture.h), one at a time; other
// pictures, and ones too big, become a blank GIF. Anything else that isn't
// HTML streams through as it is.
//
// Wikipedia mode (wikipage.h): www.wikipedia.org gets Pollen's own
// portal, a language's home and main page the day's feed, and its search
// and Random links answers from the API, one API call at a time. Articles
// opened are kept in a history of 50, saved to NVS `pollen`/`wiki_hist`
// at most once a minute, with the last language in `wiki_lang`.
//
// Threading: a listener task and 2 workers, stacks in PSRAM, so up to 2
// fetches at once and the rest wait in a queue. /go requests are handed
// to the workers as async httpd requests. Off by default; the setting is
// in NVS `pollen`/`proxy`.
#ifndef WEBPROXY_H
#define WEBPROXY_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_http_server.h"

#define WEBPROXY_PORT 8080

// From app_main, after pppserver_init and tls_offload_init.
bool webproxy_init(void);

// Any task.
bool webproxy_on(void);
// Saves it to NVS from the caller's task; false if that failed (the new
// value is still used).
bool webproxy_set(bool on);
// Page part size in KB: 16, 30 (the default) or 60, saved to NVS
// `pollen`/`proxy_page` from the caller's task; false if that failed (the
// new value is still used).
int webproxy_page_kb(void);
bool webproxy_set_page_kb(int kb);

typedef enum {
    WEBPROXY_PICTURES_OFF,      // "[alt]" links; a picture followed comes in grey
    WEBPROXY_PICTURES_GREY,     // 16 greys, the default
    WEBPROXY_PICTURES_COLOUR,   // the 216 web colours
} webproxy_pictures_mode;

// Pictures and their width (160, the default, or 320), saved to NVS
// `pollen`/`proxy_pics` and `proxy_picw` from the caller's task; false if
// that failed (the new value is still used).
webproxy_pictures_mode webproxy_pictures(void);
bool webproxy_set_pictures(webproxy_pictures_mode m);
int webproxy_picture_width(void);
bool webproxy_set_picture_width(int width);

// Wikipedia mode (on by default): Wikipedia's addresses answered from its
// APIs with Pollen's own small pages; off, Wikipedia is fetched and
// filtered as any other site. Saved to NVS `pollen`/`proxy_wiki` from the
// caller's task; false if that failed (the new value is still used).
bool webproxy_wiki(void);
bool webproxy_set_wiki(bool on);

typedef struct {
    bool on;
    int busy;               // fetches running now
    uint32_t fetches;       // since boot
    uint32_t errors;
    uint32_t kb_in;         // from sites
    uint32_t kb_out;        // to the PDA
    int cached;             // pages in the cache
    uint32_t cache_kb;
    int http_only;          // hosts remembered as plain HTTP
    uint32_t pictures;      // converted since boot
    uint32_t blanks;        // pictures sent blank: unknown kind, too big or broken
    int stack_free;         // least free worker stack in bytes, -1 before start
    char last_error[96];
} webproxy_state;

void webproxy_status(webproxy_state *st);

// web.c's /go handler, after its own checks: takes the request over.
esp_err_t webproxy_go(httpd_req_t *req);

#endif
