// SPDX-License-Identifier: GPL-3.0-or-later
// See webproxy.h. The parsing is in htmlfilter.c, urlx.c, charset.c,
// pagesplit.c and httpx.c; this file does the sockets, TLS and cache.
#include "webproxy.h"
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "gunzip.h"
#include "htmlfilter.h"
#include "httpx.h"
#include "jsonx.h"
#include "lwip/sockets.h"
#include "nvs.h"
#include "pagesplit.h"
#include "picture.h"
#include "palmdoc.h"
#include "pppserver.h"
#include "storage.h"
#include "tls.h"
#include "urlx.h"
#include "webform.h"
#include "wifi.h"
#include "wikiart.h"
#include "wikidoc.h"
#include "wikipage.h"

static const char *TAG = "proxy";

#define NVS_NS "pollen"
#define WORKERS 2
#define WORKER_STACK 32768      // in PSRAM; the filter and URL code keep several 2 KB buffers on the stack
#define LISTEN_STACK 3072
#define QUEUE_LEN 4
#define GO_MAX 4                // /go jobs at once; web.c keeps 6 httpd sockets
#define HEAD_MAX 32768          // a site's reply head; Wikipedia articles send about 9.5 KB
#define REQ_MAX 4096            // a browser's request head
#define BODY_MAX 16384          // form data from the PDA
#define IO_SIZE 4096
#define RAW_MAX (1024 * 1024)   // raw HTML read, then the page is cut
#define OUT_MAX (512 * 1024)    // filtered HTML kept
#define CACHE_PAGES 4
#define HTTP_ONLY_MAX 64
#define COOKIE_MAX 4096
#define SETC_MAX 4096
#define REDIRECTS 5
#define INFO_MAX 8             // 1xx heads skipped before a reply
#define WIKI_PAGE_MAX (64 * 1024)   // one of Pollen's own Wikipedia pages
#define WIKI_FEEDS 3            // feed pages kept, by language and mode
#define WIKI_MAINS 8            // main page names kept, by language
#define WIKI_SAVE_MS 600000     // history goes to NVS at most this often, and when a call ends
#define WIKI_INFO_RETRY_MS 600000 // a failed siteinfo call isn't tried again for a language before this
#define WIKI_CHECK_MS 15000     // how often worker 0 looks for history to save
#define WIKI_TEXT_MAX (768 * 1024)  // an article's wikitext kept; longer ones fetch sections alone
#define WIKI_ARTS 3             // articles kept, wikitext and sections
#define WIKI_ARTS_BYTES (1024 * 1024)   // their wikitext together
#define WIKI_SECS 8             // made pages kept, the last ones used
#define WIKI_SECS_BYTES (256 * 1024)
#define WIKI_SEC_ONE_MAX (96 * 1024)    // a bigger page isn't kept
#define WIKI_WORK_MAX (640 * 1024)      // the converter's work memory at most
#define WIKI_IB_SIZE 16384      // infobox lines
#define WIKI_FULL_MAX (256 * 1024)      // a Full version page, filtered
#define WIKI_SAVE_GAP_MS 1000  // between sections fetched alone for a saved article
#define WIKI_SAVE_WORK (96 * 1024)  // wikitext a section fetched alone is converted from, at least
#define WIKI_SAVE_SECS 16       // sections fetched alone for a saved article, at most
#define WIKI_SAVE_FETCH_MS 30000    // and the time spent on them, at most
#define DRIVE_WAIT_MS 5000      // the outbox copy waits this long for the drive
#define FLASH_STACK 4096        // the flash task's stack, internal RAM
#define WM_WAIT_MAX 600         // a Retry-After longer than this, in seconds, is cut
// Milliseconds.
#define TRY_TLS_MS 5000         // port 443 for an http:// address
#define CONNECT_MS 15000
#define HANDSHAKE_MS 15000
#define READ_MS 20000
#define PDA_REQ_MS 20000        // the PDA's whole request, head and body
#define FETCH_MS 90000          // a whole fetch from the site, redirects too
#define PDA_SEND_MS 60000       // a 30 KB part over IR takes about 6 s

static const char UA[] = HTTPX_USER_AGENT;
static const char SEARCH[] = "https://html.duckduckgo.com/html/?q=";

typedef enum { JOB_PROXY, JOB_GO } job_kind;

typedef struct {
    job_kind kind;
    int fd;                 // the PDA's socket
    httpd_req_t *req;       // JOB_GO: the async copy, done with when the job is
    char *query;            // JOB_GO: the query string, or NULL
    char *body;             // JOB_GO: POST data, or NULL
    size_t body_len;
} job;

// A cached page: its parts one after another in blob.
typedef struct {
    uint32_t id;
    int refs;               // under cache_lock
    uint32_t used;          // for least recently used
    int nparts;
    size_t *offs;           // nparts + 1
    char *blob;
} page;

// A connection to a site, plain or TLS.
typedef struct {
    int fd;
    tls_conn *tls;
} conn;

// One fetch's reply.
typedef struct {
    conn c;
    bool tls;
    int status;
    long long clen;         // -1 if not given
    bool chunked;
    httpx_chunk ch;
    size_t left_off, left_len;  // body bytes that came with the head
    uint64_t got;
    bool eof;
    bool gzip;              // Content-Encoding: gzip
    char type[64], charset[24];
    char ctype[128], enc[64];   // Content-Type and Content-Encoding as given, made safe
    char location[URLX_MAX];
    char disp[160];
    char retry[40];         // Retry-After, as given
    int64_t end;            // the fetch's deadline, now_ms() time
} reply;

// Each worker's memory, in PSRAM.
typedef struct {
    int index;
    hf filt;
    char head[HEAD_MAX + 1];
    char req[REQ_MAX + 1];
    uint8_t io[IO_SIZE];
    char url[URLX_MAX], next[URLX_MAX], tmp[URLX_MAX * 3 + 16];
    char cookie[COOKIE_MAX];
    char cookie_plain[COOKIE_MAX];  // the ones not set over HTTPS
    char setc[SETC_MAX];
    size_t setc_len;
    char auth[256];
    char body[BODY_MAX + 1];
    size_t body_len;
    char line[1024];
    char host[URLX_HOST_MAX + 1];
    char *out;
    size_t out_len, out_cap;
    bool out_full;
    // Wikipedia mode.
    char api[URLX_MAX];
    bool json;              // asking an API: Accept JSON
    bool gzip_ok;           // Accept-Encoding: gzip
    // X-Pollen: raw, the reply goes through as it came; ae is the
    // browser's Accept-Encoding, sent on to the site.
    bool raw;
    char ae[128];
    wp_route route;
    union {
        wp_feed feed;
        wp_search search;
        wp_query query;
        wa_article art;
        wa_query aq;
        wa_full full;
    } wk;
    ps_iter it;
    ps_part part;
    reply r;
    // Where the PDA is: a socket of ours, or httpd's under an async request.
    int pda;
    urlx_mode mode;
    bool ok;                // the PDA's side still takes data
    SemaphoreHandle_t flash_done;   // given by the flash task after this worker's job
} wctx;

static volatile bool proxy_on;
static QueueHandle_t jobs;
static SemaphoreHandle_t cache_lock;
static page *cache[CACHE_PAGES];
static uint32_t cache_tick, next_id;
static portMUX_TYPE lock = portMUX_INITIALIZER_UNLOCKED;
static uint32_t http_only[HTTP_ONLY_MAX];   // FNV-1a of the host name, under lock
static int http_only_n, http_only_next;
static atomic_int busy, go_jobs;
static atomic_uint fetches, errors, bytes_in, bytes_out, pictures_done, blanks;
static volatile uint8_t pictures = WEBPROXY_PICTURES_GREY;
static volatile uint16_t pic_width = 160;
static volatile uint8_t page_kb = 30;
static volatile bool wiki_on = true;
static SemaphoreHandle_t pic_lock;          // one picture conversion at a time
static TaskHandle_t workers[WORKERS];
static char last_error[96];                 // under lock
static int64_t wm_until;                    // no Wikimedia requests before this now_ms() time, under lock

// Wikipedia mode's own state, in PSRAM.
typedef struct {
    char lang[WP_LANG_MAX + 1];
    uint8_t mode;
    int ymd;                // the day, yyyymmdd
    char title[128];
    char *body;             // in PSRAM
    size_t len;
    uint32_t used;
} feed_entry;

// An article's wikitext and sections, and its picture and languages once asked.
typedef struct {
    wa_article a;               // text and sec owned here; a.title is Wikipedia's
    char lang[WP_LANG_MAX + 1];
    int refs;                   // workers using it; freed only at 0
    uint32_t used;
    bool asked;                 // the query call is done: thumb and langs are set
    uint16_t thumb_w;           // the width thumb was asked at
    char thumb[URLX_MAX];
    char *langs;
    size_t langs_len;
} wiki_art;

// A page made from an article, as sent.
typedef struct {
    char lang[WP_LANG_MAX + 1];
    char title[WP_TITLE_MAX];   // Wikipedia's
    char from[WP_TITLE_MAX];    // a redirect that led there, or ""
    int section;
    bool full;                  // the Full version
    uint8_t mode, pics;
    uint16_t width;
    char page_title[128];
    char *body;
    size_t len;
    uint32_t used;
} wiki_sec;

typedef struct {
    SemaphoreHandle_t lock;     // everything below
    SemaphoreHandle_t api;      // one Wikipedia API call at a time
    char lang[WP_LANG_MAX + 1]; // the last language used
    wp_hist hist;
    bool dirty;                 // lang or hist not saved yet
    bool saving;                // a worker is writing the save
    bool was_up;                // a call was up when last looked at
    int64_t saved_ms;
    struct {
        char lang[WP_LANG_MAX + 1];
        char title[WP_TITLE_MAX];   // "" if siteinfo failed
        int64_t retry_ms;           // then: when to ask again
        wp_ns ns;
    } mains[WIKI_MAINS];
    int next_main;
    feed_entry feeds[WIKI_FEEDS];
    wiki_art *arts[WIKI_ARTS];
    wiki_sec secs[WIKI_SECS];
    uint32_t tick;
    char save_buf[WP_HIST_SAVE_MAX];
} wiki_state;

static wiki_state *wiki;

static int64_t now_ms(void)
{
    return esp_timer_get_time() / 1000;
}

static void set_error(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void set_error(const char *fmt, ...)
{
    char buf[sizeof(last_error)];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    atomic_fetch_add(&errors, 1);
    portENTER_CRITICAL(&lock);
    memcpy(last_error, buf, sizeof(buf));
    portEXIT_CRITICAL(&lock);
    ESP_LOGW(TAG, "%s", buf);
}

// --- Flash ---

// The workers' stacks are in PSRAM, and a flash write or read (NVS, files
// under /data) disables the cache, which asserts on such a task. Workers
// hand those jobs to the flash task, whose stack is internal, and wait for
// them. The job's data can stay in PSRAM.
typedef struct {
    void (*fn)(void *arg);
    void *arg;
    SemaphoreHandle_t done;
} flash_job;

static QueueHandle_t flash_q;

static void flash_task(void *arg)
{
    for (;;) {
        flash_job j;
        if (xQueueReceive(flash_q, &j, portMAX_DELAY) == pdTRUE) {
            j.fn(j.arg);
            xSemaphoreGive(j.done);
            if (uxTaskGetStackHighWaterMark(NULL) < 512) {
                ESP_LOGW(TAG, "flash task: %u bytes of stack left", (unsigned)uxTaskGetStackHighWaterMark(NULL));
            }
        }
    }
}

// Runs fn(arg) on the flash task and waits for it to finish. False (fn not
// run) if there's no flash task.
static bool flash_run(wctx *w, void (*fn)(void *arg), void *arg)
{
    flash_job j = {fn, arg, w->flash_done};
    if (!flash_q || !w->flash_done || xQueueSend(flash_q, &j, portMAX_DELAY) != pdTRUE) {
        return false;
    }
    xSemaphoreTake(w->flash_done, portMAX_DELAY);
    return true;
}

// --- Settings ---

bool webproxy_on(void)
{
    return proxy_on;
}

static bool save_u8(const char *key, uint8_t v)
{
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) != ESP_OK) {
        return false;
    }
    bool ok = nvs_set_u8(h, key, v) == ESP_OK && nvs_commit(h) == ESP_OK;
    nvs_close(h);
    return ok;
}

bool webproxy_set(bool on)
{
    proxy_on = on;
    return save_u8("proxy", on ? 1 : 0);
}

int webproxy_page_kb(void)
{
    return page_kb;
}

// Stored as 0 for 16, 1 for 30 and 2 for 60.
bool webproxy_set_page_kb(int kb)
{
    page_kb = kb <= 16 ? 16 : kb >= 60 ? 60 : 30;
    return save_u8("proxy_page", page_kb == 16 ? 0 : page_kb == 30 ? 1 : 2);
}

webproxy_pictures_mode webproxy_pictures(void)
{
    return (webproxy_pictures_mode)pictures;
}

bool webproxy_set_pictures(webproxy_pictures_mode m)
{
    pictures = (uint8_t)m;
    return save_u8("proxy_pics", (uint8_t)m);
}

int webproxy_picture_width(void)
{
    return pic_width;
}

// Stored as 0 for 160 and 1 for 320.
bool webproxy_set_picture_width(int width)
{
    pic_width = width >= 320 ? 320 : 160;
    return save_u8("proxy_picw", pic_width == 320 ? 1 : 0);
}

bool webproxy_wiki(void)
{
    return wiki_on;
}

bool webproxy_set_wiki(bool on)
{
    wiki_on = on;
    return save_u8("proxy_wiki", on ? 1 : 0);
}

// --- Hosts that only do plain HTTP ---

static uint32_t host_hash(const char *host)
{
    uint32_t h = 2166136261u;
    for (; *host; host++) {
        h = (h ^ (uint8_t)*host) * 16777619u;
    }
    return h;
}

static bool is_http_only(const char *host)
{
    uint32_t h = host_hash(host);
    bool found = false;
    portENTER_CRITICAL(&lock);
    for (int i = 0; i < http_only_n && !found; i++) {
        found = http_only[i] == h;
    }
    portEXIT_CRITICAL(&lock);
    return found;
}

static void remember_http_only(const char *host)
{
    uint32_t h = host_hash(host);
    if (is_http_only(host)) {
        return;
    }
    portENTER_CRITICAL(&lock);
    http_only[http_only_next] = h;
    http_only_next = (http_only_next + 1) % HTTP_ONLY_MAX;
    if (http_only_n < HTTP_ONLY_MAX) {
        http_only_n++;
    }
    portEXIT_CRITICAL(&lock);
}

// --- Connections to sites ---

static bool wait_fd(int s, bool write, int ms)
{
    fd_set set;
    FD_ZERO(&set);
    FD_SET(s, &set);
    struct timeval tv = {.tv_sec = ms / 1000, .tv_usec = (ms % 1000) * 1000};
    return select(s + 1, write ? NULL : &set, write ? &set : NULL, NULL, &tv) > 0;
}

static int conn_read(conn *c, void *buf, size_t n, int ms)
{
    if (c->tls) {
        return tls_conn_read(c->tls, buf, n, ms);
    }
    int64_t end = now_ms() + ms;
    for (;;) {
        int r = recv(c->fd, buf, n, 0);
        if (r >= 0) {
            return r;
        }
        if (errno != EAGAIN && errno != EWOULDBLOCK) {
            return -1;
        }
        int64_t left = end - now_ms();
        if (left <= 0) {
            return -1;
        }
        wait_fd(c->fd, false, left < 1000 ? (int)left : 1000);
    }
}

static bool conn_write(conn *c, const void *buf, size_t n, int ms)
{
    if (c->tls) {
        return tls_conn_write(c->tls, buf, n, ms);
    }
    int64_t end = now_ms() + ms;
    const char *p = buf;
    while (n) {
        int r = send(c->fd, p, n, 0);
        if (r > 0) {
            p += r;
            n -= (size_t)r;
            continue;
        }
        if (r < 0 && errno != EAGAIN && errno != EWOULDBLOCK) {
            return false;
        }
        int64_t left = end - now_ms();
        if (left <= 0) {
            return false;
        }
        wait_fd(c->fd, true, left < 1000 ? (int)left : 1000);
    }
    return true;
}

static void conn_close(conn *c)
{
    if (c->tls) {
        tls_conn_close(c->tls);
    } else if (c->fd >= 0) {
        close(c->fd);
    }
    c->tls = NULL;
    c->fd = -1;
}

typedef struct {
    tls_err e;
    const char *text;
} fail;

// ms, or less if the fetch's deadline comes first; 0 once it has passed.
static int until(const reply *r, int ms)
{
    int64_t left = r->end - now_ms();
    return left <= 0 ? 0 : left < ms ? (int)left : ms;
}

static int site_read(reply *r, void *buf, size_t n)
{
    // A tick for core 0's idle task: filtering and pictures run between reads that may never block.
    vTaskDelay(1);
    int ms = until(r, READ_MS);
    return ms ? conn_read(&r->c, buf, n, ms) : -1;
}

static bool site_write(reply *r, const void *buf, size_t n)
{
    int ms = until(r, READ_MS);
    return ms && conn_write(&r->c, buf, n, ms);
}

// Connects for url: https as asked, http tried over HTTPS first unless the
// host is known to be plain or the URL names a port. *tls says which.
static bool site_open(wctx *w, const char *url, conn *c, bool *tls, fail *why)
{
    bool https, given;
    uint16_t port;
    const char *target;
    size_t tl;
    c->fd = -1;
    c->tls = NULL;
    if (!urlx_target(url, &https, w->host, &port, &given, &target, &tl)) {
        why->e = TLS_ERR_BADREQ;
        why->text = "not a web address";
        return false;
    }
    if (!wifi_connected()) {
        why->e = TLS_ERR_NOWIFI;
        why->text = "Pollen isn't on Wi-Fi";
        return false;
    }
    int so = 0, err = 0;
    bool try_tls = https || (!given && !is_http_only(w->host));
    int ms = until(&w->r, https ? CONNECT_MS : TRY_TLS_MS);
    if (try_tls && ms) {
        int fd = tls_tcp_open(w->host, https ? port : 443, ms, &why->e, &why->text, &so);
        ms = until(&w->r, HANDSHAKE_MS);
        if (fd >= 0 && !ms) {
            close(fd);
            why->e = TLS_ERR_TIMEOUT;
            why->text = "took too long";
            return false;
        }
        if (fd >= 0) {
            c->tls = tls_conn_start(fd, w->host, ms, &why->e, &why->text, &err);
            if (!c->tls) {
                if (err) {
                    ESP_LOGW(TAG, "%s: mbedTLS -0x%04x", w->host, (unsigned)-err);
                }
                return false;
            }
            *tls = true;
            return true;
        }
        // Only a refusal or no answer means no HTTPS there.
        bool fall_back = !https && (so == ECONNREFUSED || why->e == TLS_ERR_TIMEOUT);
        if (!fall_back) {
            return false;
        }
    }
    ms = until(&w->r, CONNECT_MS);
    if (!ms) {
        why->e = TLS_ERR_TIMEOUT;
        why->text = "took too long";
        return false;
    }
    c->fd = tls_tcp_open(w->host, port, ms, &why->e, &why->text, &so);
    if (c->fd < 0) {
        return false;
    }
    if (try_tls) {
        remember_http_only(w->host);
    }
    *tls = false;
    return true;
}

// --- The PDA's side ---

static bool pda_send(wctx *w, const void *buf, size_t n)
{
    if (!w->ok) {
        return false;
    }
    int64_t end = now_ms() + PDA_SEND_MS;
    const char *p = buf;
    while (n) {
        int r = send(w->pda, p, n, 0);
        if (r > 0) {
            p += r;
            n -= (size_t)r;
            atomic_fetch_add(&bytes_out, (unsigned)r);
            continue;
        }
        if ((r < 0 && errno != EAGAIN && errno != EWOULDBLOCK) || now_ms() > end) {
            w->ok = false;
            return false;
        }
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    return true;
}

static bool pda_sends(wctx *w, const char *s)
{
    return pda_send(w, s, strlen(s));
}

// The PDA has closed its socket (or it broke), so its fetch can stop.
static bool pda_gone(wctx *w)
{
    if (!w->ok) {
        return true;
    }
    char c;
    int n = recv(w->pda, &c, 1, MSG_PEEK | MSG_DONTWAIT);
    if (n == 0 || (n < 0 && errno != EAGAIN && errno != EWOULDBLOCK)) {
        w->ok = false;
        return true;
    }
    return false;
}

// Up to n bytes of the PDA's request, by the deadline end.
static int pda_recv(wctx *w, void *buf, size_t n, int64_t end)
{
    int64_t left = end - now_ms();
    if (left <= 0) {
        return -1;
    }
    struct timeval tv = {.tv_sec = (time_t)(left / 1000), .tv_usec = (suseconds_t)(left % 1000) * 1000};
    setsockopt(w->pda, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    return recv(w->pda, buf, n, 0);
}

static const char *reason(int status)
{
    switch (status) {
    case 200:
        return "OK";
    case 302:
        return "Found";
    case 400:
        return "Bad Request";
    case 403:
        return "Forbidden";
    case 404:
        return "Not Found";
    case 413:
        return "Too Large";
    case 501:
        return "Not Implemented";
    case 502:
        return "Bad Gateway";
    case 503:
        return "Service Unavailable";
    case 504:
        return "Gateway Timeout";
    default:
        return status < 300 ? "OK" : status < 400 ? "Moved" : status < 500 ? "Client Error" : "Server Error";
    }
}

// Status line and the usual headers. len < 0 leaves out Content-Length
// (the close marks the end). The cookies collected go along in proxy mode.
static bool pda_head(wctx *w, int status, const char *type, long long len, const char *extra)
{
    int n = snprintf(w->line, sizeof(w->line), "HTTP/1.0 %d %s\r\nContent-Type: %s\r\nConnection: close\r\n", status,
                     reason(status), type);
    if (len >= 0) {
        n += snprintf(w->line + n, sizeof(w->line) - (size_t)n, "Content-Length: %lld\r\n", len);
    }
    if (n >= (int)sizeof(w->line)) {
        n = (int)sizeof(w->line) - 1;
    }
    return pda_send(w, w->line, (size_t)n) && (!extra || pda_sends(w, extra)) && (w->mode != URLX_PROXY || pda_send(w, w->setc, w->setc_len)) &&
           pda_send(w, "\r\n", 2);
}

// A short page of our own, Windows-1252.
static void pda_page(wctx *w, int status, const char *title, const char *body_html)
{
    size_t n = (size_t)snprintf(w->tmp, sizeof(w->tmp), "<html><head><title>%s</title></head><body>%s%s</body></html>",
                                title, body_html, w->mode == URLX_GO ? "<p><a href=\"/go\">Address</a></p>" : "");
    if (n >= sizeof(w->tmp)) {
        n = sizeof(w->tmp) - 1;
    }
    if (pda_head(w, status, "text/html; charset=windows-1252", (long long)n, "Cache-Control: no-cache\r\n")) {
        pda_send(w, w->tmp, n);
    }
}

static void error_page(wctx *w, const char *host, tls_err e, const char *text)
{
    char esc[160], msg[400];
    web_escape(host, esc, sizeof(esc));
    snprintf(msg, sizeof(msg), "<p>Couldn't load %s: %s (%s).</p>", esc, text, tls_err_name(e));
    set_error("%s: %s (%s)", host, text, tls_err_name(e));
    pda_page(w, e == TLS_ERR_TIMEOUT ? 504 : 502, "Can't load page", msg);
}

// --- Cache ---

static void page_free(page *p)
{
    heap_caps_free(p->offs);
    heap_caps_free(p->blob);
    heap_caps_free(p);
}

static void page_put(page *p)
{
    if (!p) {
        return;
    }
    xSemaphoreTake(cache_lock, portMAX_DELAY);
    bool gone = --p->refs == 0;
    xSemaphoreGive(cache_lock);
    if (gone) {
        page_free(p);
    }
}

static page *page_get(uint32_t id)
{
    page *found = NULL;
    xSemaphoreTake(cache_lock, portMAX_DELAY);
    for (int i = 0; i < CACHE_PAGES; i++) {
        if (cache[i] && cache[i]->id == id) {
            found = cache[i];
            found->refs++;
            found->used = ++cache_tick;
        }
    }
    xSemaphoreGive(cache_lock);
    return found;
}

// Into the cache, pushing out the page least recently used. p keeps the
// caller's reference.
static void page_add(page *p)
{
    page *old = NULL;
    xSemaphoreTake(cache_lock, portMAX_DELAY);
    int slot = -1;
    for (int i = 0; i < CACHE_PAGES; i++) {
        if (!cache[i]) {
            slot = i;
            break;
        }
        if (slot < 0 || cache[i]->used < cache[slot]->used) {
            slot = i;
        }
    }
    old = cache[slot];
    if (old && --old->refs != 0) {
        old = NULL;
    }
    p->refs++;
    p->used = ++cache_tick;
    cache[slot] = p;
    xSemaphoreGive(cache_lock);
    if (old) {
        page_free(old);
    }
}

// Sends part n (from 1) of p.
static void send_part(wctx *w, page *p, int n, int status)
{
    if (n < 1 || n > p->nparts) {
        pda_page(w, 404, "No such part", "<p>That part of the page isn't there.</p>");
        return;
    }
    size_t len = p->offs[n] - p->offs[n - 1];
    if (pda_head(w, status, "text/html; charset=windows-1252", (long long)len, "Cache-Control: no-cache\r\n")) {
        pda_send(w, p->blob + p->offs[n - 1], len);
    }
}

// --- Filtering ---

static void filter_out(void *user, const char *data, size_t n)
{
    wctx *w = user;
    if (w->out_full) {
        return;
    }
    if (w->out_len + n > w->out_cap) {
        size_t cap = w->out_cap ? w->out_cap * 2 : 64 * 1024;
        while (cap < w->out_len + n) {
            cap *= 2;
        }
        if (cap > OUT_MAX) {
            cap = OUT_MAX;
        }
        char *nb = w->out_len + n <= cap ? heap_caps_realloc(w->out, cap, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) : NULL;
        if (!nb) {
            w->out_full = true;
            return;
        }
        w->out = nb;
        w->out_cap = cap;
    }
    memcpy(w->out + w->out_len, data, n);
    w->out_len += n;
}

// Splits the filtered page into parts, the parts into a new cached page.
static page *build_page(wctx *w, int cut_kb, const char *title)
{
    int kb = webproxy_page_kb();
    size_t limit = (size_t)kb * 1024 - 1024;
    int total = 0;
    ps_init(&w->it, w->out, w->out_len, limit);
    while (ps_next(&w->it, &w->part)) {
        total++;
    }
    if (!total) {
        // An empty page still gets its title and links.
        total = 1;
    }
    page *p = heap_caps_calloc(1, sizeof(page), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    size_t cap = w->out_len + (size_t)total * 2048 + 4096;
    if (p) {
        p->offs = heap_caps_calloc((size_t)total + 1, sizeof(size_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        p->blob = heap_caps_malloc(cap, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    }
    if (!p || !p->offs || !p->blob) {
        if (p) {
            heap_caps_free(p->offs);
            heap_caps_free(p->blob);
            heap_caps_free(p);
        }
        return NULL;
    }
    portENTER_CRITICAL(&lock);
    p->id = ++next_id;
    portEXIT_CRITICAL(&lock);
    p->nparts = total;
    p->refs = 1;
    char base[64];
    if (w->mode == URLX_GO) {
        snprintf(base, sizeof(base), "/go?p=%lu", (unsigned long)p->id);
    } else {
        pppserver_state ps;
        pppserver_status(&ps);
        const uint8_t *b = (const uint8_t *)&ps.server_ip;
        snprintf(base, sizeof(base), "http://%u.%u.%u.%u/go?p=%lu", b[0], b[1], b[2], b[3], (unsigned long)p->id);
    }
    ps_init(&w->it, w->out, w->out_len, limit);
    size_t at = 0;
    for (int n = 1; n <= total; n++) {
        if (!ps_next(&w->it, &w->part)) {
            memset(&w->part, 0, sizeof(w->part));
        }
        size_t room = (size_t)kb * 1024 + PS_PRE_MAX + PS_POST_MAX + 2048;
        if (at + room > cap) {
            size_t ncap = at + room + (size_t)(total - n) * 2048;
            char *nb = heap_caps_realloc(p->blob, ncap, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
            if (!nb) {
                page_free(p);
                return NULL;
            }
            p->blob = nb;
            cap = ncap;
        }
        p->offs[n - 1] = at;
        at += ps_page(p->blob + at, room, title, w->out ? w->out : "", &w->part, n, total, base,
                      w->mode == URLX_GO, cut_kb);
    }
    p->offs[total] = at;
    // Give back what the parts didn't use.
    char *nb = heap_caps_realloc(p->blob, at ? at : 1, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (nb) {
        p->blob = nb;
    }
    return p;
}

// --- Fetching ---

// Reads the reply head into w->head and parses it. Collects Set-Cookie
// lines for the PDA (proxy mode) and their pairs for the next hop.
static bool read_head(wctx *w, reply *r, fail *why)
{
    size_t len = 0, hl = 0;
    int info = 0;
    for (;;) {
        if (len >= HEAD_MAX) {
            why->e = TLS_ERR_TLS;
            why->text = "reply head too long";
            return false;
        }
        int n = site_read(r, w->head + len, HEAD_MAX - len);
        if (n <= 0) {
            why->e = n < 0 ? TLS_ERR_TIMEOUT : TLS_ERR_CONNECT;
            why->text = n < 0 ? "no reply" : "closed with no reply";
            return false;
        }
        atomic_fetch_add(&bytes_in, (unsigned)n);
        len += (size_t)n;
        w->head[len] = 0;
        // 100 Continue, 103 Early Hints and the like: the real head follows.
        long h = httpx_skip_info(w->head, &len, &info, INFO_MAX);
        if (h < 0) {
            why->e = TLS_ERR_TLS;
            why->text = "too many 1xx replies";
            return false;
        }
        if (h) {
            hl = (size_t)h;
            r->status = httpx_status(w->head, hl);
            break;
        }
    }
    if (r->status < 0) {
        why->e = TLS_ERR_TLS;
        why->text = "not an HTTP reply";
        return false;
    }
    r->left_off = hl;
    r->left_len = len - hl;
    r->clen = -1;
    r->chunked = false;
    r->gzip = false;
    r->type[0] = r->charset[0] = r->location[0] = r->disp[0] = r->retry[0] = 0;
    r->ctype[0] = r->enc[0] = 0;
    httpx_chunk_init(&r->ch);
    r->got = 0;
    r->eof = false;
    size_t pos = 0, nl, vl;
    const char *name, *val;
    while (httpx_next_header(w->head, hl, &pos, &name, &nl, &val, &vl)) {
        if (httpx_is(name, nl, "content-type")) {
            httpx_ctype(val, vl, r->type, sizeof(r->type), r->charset, sizeof(r->charset));
            httpx_header_safe(val, vl, r->ctype, sizeof(r->ctype));
        } else if (httpx_is(name, nl, "content-length")) {
            r->clen = strtoll(val, NULL, 10);
        } else if (httpx_is(name, nl, "content-encoding")) {
            r->gzip = (vl == 4 && !strncasecmp(val, "gzip", 4)) || (vl == 6 && !strncasecmp(val, "x-gzip", 6));
            httpx_header_safe(val, vl, r->enc, sizeof(r->enc));
        } else if (httpx_is(name, nl, "transfer-encoding")) {
            r->chunked = vl >= 7 && !strncasecmp(val + vl - 7, "chunked", 7);
        } else if (httpx_is(name, nl, "location")) {
            size_t k = vl < sizeof(r->location) - 1 ? vl : sizeof(r->location) - 1;
            memcpy(r->location, val, k);
            r->location[k] = 0;
        } else if (httpx_is(name, nl, "content-disposition")) {
            httpx_header_safe(val, vl, r->disp, sizeof(r->disp));
        } else if (httpx_is(name, nl, "retry-after")) {
            httpx_header_safe(val, vl, r->retry, sizeof(r->retry));
        } else if (httpx_is(name, nl, "set-cookie") && w->mode == URLX_PROXY) {
            char c[1024];
            size_t cl = httpx_cookie_clean(val, vl, c, sizeof(c));
            if (cl && w->setc_len + cl + 16 < SETC_MAX) {
                w->setc_len += (size_t)snprintf(w->setc + w->setc_len, SETC_MAX - w->setc_len, "Set-Cookie: %s\r\n", c);
            }
            // For the next hop; one set over HTTPS doesn't go on a plain one.
            const char *pair;
            size_t pl = httpx_cookie_pair(val, vl, &pair);
            for (int k = r->tls ? 1 : 0; k < 2 && pl; k++) {
                char *jar = k ? w->cookie : w->cookie_plain;
                size_t cur = strlen(jar);
                if (cur + pl + 3 < COOKIE_MAX) {
                    snprintf(jar + cur, COOKIE_MAX - cur, "%s%.*s", cur ? "; " : "", (int)pl, pair);
                }
            }
        }
    }
    if (r->chunked) {
        r->clen = -1;
    }
    return true;
}

// Body bytes: >0, 0 at the end, -1 for an error.
static int body_read(reply *r, char *head, uint8_t *buf, size_t size)
{
    for (;;) {
        if (r->eof || (!r->chunked && r->clen >= 0 && r->got >= (uint64_t)r->clen)) {
            return 0;
        }
        size_t n;
        if (r->left_len) {
            n = r->left_len < size ? r->left_len : size;
            memcpy(buf, head + r->left_off, n);
            r->left_off += n;
            r->left_len -= n;
        } else {
            int k = site_read(r, buf, size);
            if (k < 0) {
                return -1;
            }
            if (k == 0) {
                r->eof = true;
                // A cut chunked or sized body still gives what came.
                return 0;
            }
            atomic_fetch_add(&bytes_in, (unsigned)k);
            n = (size_t)k;
        }
        if (r->chunked) {
            n = httpx_chunk_feed(&r->ch, buf, n);
            if (r->ch.bad) {
                return -1;
            }
            if (r->ch.done) {
                r->eof = true;
            }
            if (!n) {
                continue;
            }
        } else if (r->clen >= 0 && r->got + n > (uint64_t)r->clen) {
            n = (size_t)((uint64_t)r->clen - r->got);
        }
        r->got += n;
        return (int)n;
    }
}

static bool send_request(wctx *w, reply *r, const char *url, bool post, const char *body, size_t blen)
{
    bool https, given;
    uint16_t port;
    const char *target;
    size_t tl;
    if (!urlx_target(url, &https, w->host, &port, &given, &target, &tl)) {
        return false;
    }
    int n = httpx_request_start(w->tmp, sizeof(w->tmp), post, target, tl, w->host, given, port, UA,
                                w->json ? "application/json" : "text/html,application/xhtml+xml,*/*;q=0.8",
                                w->raw ? w->ae : w->gzip_ok ? "gzip" : "identity", blen);
    if (n < 0 || n >= (int)sizeof(w->tmp) - 2) {
        return false;
    }
    if (!site_write(r, w->tmp, (size_t)n)) {
        return false;
    }
    const char *jar = r->tls ? w->cookie : w->cookie_plain;
    if (jar[0]) {
        if (!site_write(r, "Cookie: ", 8) || !site_write(r, jar, strlen(jar)) ||
            !site_write(r, "\r\n", 2)) {
            return false;
        }
    }
    if (w->auth[0]) {
        n = snprintf(w->tmp, sizeof(w->tmp), "Authorization: %s\r\n", w->auth);
        if (!site_write(r, w->tmp, (size_t)n)) {
            return false;
        }
    }
    return site_write(r, "\r\n", 2) && (!post || !blen || site_write(r, body, blen));
}

// Filters an HTML reply into a cached page and sends its first part.
static void serve_html(wctx *w, reply *r, const uint8_t *first, size_t first_len)
{
    hf_config hc = {
        .mode = w->mode,
        .url = w->url,
        .charset = cs_from_name(r->charset, strlen(r->charset)),
        .out = filter_out,
        .user = w,
        .pictures = pictures != WEBPROXY_PICTURES_OFF,
        .pic_width = pic_width,
    };
    w->out_len = 0;
    w->out_full = false;
    hf_init(&w->filt, &hc);
    size_t raw = 0;
    int cut_kb = 0;     // the cap that was hit, for the note on the page
    if (first_len) {
        hf_feed(&w->filt, first, first_len);
        raw += first_len;
    }
    int n;
    while ((n = body_read(r, w->head, w->io, sizeof(w->io))) > 0) {
        if (raw + (size_t)n > RAW_MAX) {
            n = (int)(RAW_MAX - raw);
            cut_kb = RAW_MAX / 1024;
        }
        hf_feed(&w->filt, w->io, (size_t)n);
        raw += (size_t)n;
        if (w->out_full) {
            // At the cap, or short of memory before it.
            size_t kb = w->out_cap >= OUT_MAX ? OUT_MAX / 1024 : w->out_len / 1024;
            cut_kb = kb ? (int)kb : 1;
        }
        if (cut_kb) {
            break;
        }
        if (pda_gone(w)) {
            ESP_LOGI(TAG, "%s: the PDA went, page dropped", w->host);
            hf_finish(&w->filt);
            return;
        }
    }
    if (n < 0) {
        // What came is still worth showing.
        ESP_LOGW(TAG, "%s: page cut off after %u bytes", w->host, (unsigned)raw);
    }
    hf_finish(&w->filt);
    page *p = build_page(w, cut_kb, hf_title(&w->filt));
    if (!p) {
        set_error("%s: out of memory for the page", w->host);
        pda_page(w, 503, "Out of memory", "<p>Pollen ran out of memory for this page.</p>");
        return;
    }
    ESP_LOGI(TAG, "#%lu %s: status %d, %u bytes, %u filtered, %d parts", (unsigned long)p->id, w->host,
             r->status, (unsigned)raw, (unsigned)w->out_len, p->nparts);
    page_add(p);
    send_part(w, p, 1, r->status);
    page_put(p);
}

// The rest of the body to the PDA as it comes.
static void send_body(wctx *w, reply *r)
{
    int n;
    while ((n = body_read(r, w->head, w->io, sizeof(w->io))) > 0) {
        // Time spent waiting on the PDA doesn't count against the site.
        int64_t t = now_ms();
        if (!pda_send(w, w->io, (size_t)n)) {
            return;
        }
        r->end += now_ms() - t;
    }
    // A short body with a Content-Length shows as cut to the browser; one
    // that ends at the close doesn't, so it's only logged here.
    if (n < 0 || (r->chunked && !r->ch.done) || (!r->chunked && r->clen >= 0 && r->got < (uint64_t)r->clen)) {
        ESP_LOGW(TAG, "%s: reply cut off after %u bytes%s", w->host, (unsigned)r->got, r->ch.bad ? ", bad chunk" : "");
    }
}

// Anything that isn't HTML goes through as it is.
static void serve_raw(wctx *w, reply *r, const uint8_t *first, size_t first_len)
{
    char type[96], extra[256] = "";
    httpx_header_safe(r->type, strlen(r->type), type, sizeof(type));
    if (!*type) {
        strcpy(type, "application/octet-stream");
    }
    if (*r->disp) {
        snprintf(extra, sizeof(extra), "Content-Disposition: %s\r\n", r->disp);
    }
    bool none = r->status == 204 || r->status == 304;
    long long len = none ? 0 : r->clen;
    if (len >= 0 && first_len && len < (long long)first_len) {
        len = -1;
    }
    if (!pda_head(w, r->status, type, len, extra) || none) {
        return;
    }
    if (first_len && !pda_send(w, first, first_len)) {
        return;
    }
    send_body(w, r);
}

// X-Pollen: raw. The reply as it came, with its own type and coding, a
// chunked one sent plain to the close.
static void serve_pass(wctx *w, reply *r)
{
    char extra[256];
    int n = 0;
    extra[0] = 0;
    if (*r->enc) {
        n += snprintf(extra + n, sizeof(extra) - (size_t)n, "Content-Encoding: %s\r\n", r->enc);
    }
    if (*r->disp && n < (int)sizeof(extra)) {
        snprintf(extra + n, sizeof(extra) - (size_t)n, "Content-Disposition: %s\r\n", r->disp);
    }
    bool none = r->status == 204 || r->status == 304;
    if (!pda_head(w, r->status, *r->ctype ? r->ctype : "application/octet-stream", none ? 0 : r->clen, extra) ||
        none) {
        return;
    }
    send_body(w, r);
}

// What picture.c reads: the bytes that came with the check for a type,
// then the rest of the body.
typedef struct {
    wctx *w;
    const uint8_t *first;
    size_t first_len;
} pic_src;

static int pic_read(void *user, uint8_t *buf, size_t n)
{
    pic_src *s = user;
    if (s->first_len) {
        size_t k = s->first_len < n ? s->first_len : n;
        memcpy(buf, s->first, k);
        s->first += k;
        s->first_len -= k;
        return (int)k;
    }
    if (pda_gone(s->w)) {
        return -1;
    }
    return body_read(&s->w->r, s->w->head, buf, n);
}

// A picture becomes a small GIF; one that can't be shown a blank GIF.
static void serve_picture(wctx *w, const uint8_t *first, size_t first_len)
{
    pic_options opt = {
        .colours = pictures == WEBPROXY_PICTURES_COLOUR ? PIC_COLOUR : PIC_GREY,
        .width = pic_width,
    };
    pic_src src = {w, first, first_len};
    pic_out o;
    xSemaphoreTake(pic_lock, portMAX_DELAY);
    int64_t t0 = now_ms();
    pic_result r = pic_convert(pic_read, &src, &opt, &o);
    xSemaphoreGive(pic_lock);
    if (r != PIC_OK) {
        atomic_fetch_add(&blanks, 1);
        ESP_LOGI(TAG, "%s: %s picture %dx%d: %s", w->host, o.kind, o.src_w, o.src_h, pic_result_text(r));
        if (pda_head(w, 200, "image/gif", (long long)pic_blank_gif_len, NULL)) {
            pda_send(w, pic_blank_gif, pic_blank_gif_len);
        }
        return;
    }
    atomic_fetch_add(&pictures_done, 1);
    ESP_LOGI(TAG, "%s: %s %dx%d to %dx%d, %u bytes in %d ms", w->host, o.kind, o.src_w, o.src_h, o.w, o.h,
             (unsigned)o.len, (int)(now_ms() - t0));
    if (pda_head(w, 200, "image/gif", (long long)o.len, NULL)) {
        pda_send(w, o.gif, o.len);
    }
    pic_free(&o);
}

// The start of a JPEG, PNG or GIF.
static bool looks_like_picture(const uint8_t *p, size_t n)
{
    return (n >= 3 && p[0] == 0xff && p[1] == 0xd8 && p[2] == 0xff) || (n >= 4 && !memcmp(p, "\x89PNG", 4)) ||
           (n >= 4 && !memcmp(p, "GIF8", 4));
}

static bool is_redirect(int s)
{
    return s == 301 || s == 302 || s == 303 || s == 307 || s == 308;
}

// --- Wikimedia's rate limit ---

// Seconds left before Pollen asks Wikimedia anything again, 0 if none.
static int wm_wait(void)
{
    portENTER_CRITICAL(&lock);
    int64_t until = wm_until;
    portEXIT_CRITICAL(&lock);
    int64_t left = until - now_ms();
    return left > 0 ? (int)((left + 999) / 1000) : 0;
}

// A 429 from a Wikimedia host: nothing more to Wikimedia for its
// Retry-After (60 s if not given, WM_WAIT_MAX at most). No retries.
static void wm_hold(const char *host, const char *retry)
{
    int secs = httpx_retry_after(retry, strlen(retry), (int64_t)time(NULL), WM_WAIT_MAX);
    int64_t until = now_ms() + (int64_t)secs * 1000;
    portENTER_CRITICAL(&lock);
    if (until > wm_until) {
        wm_until = until;
    }
    portEXIT_CRITICAL(&lock);
    set_error("%s: 429, waiting %d s", host, secs);
    ESP_LOGW(TAG, "%s: 429, no Wikimedia requests for %d s", host, secs);
}

static void slow_page(wctx *w)
{
    int secs = wm_wait();
    char wait[32], msg[200];
    wa_wait_text(secs ? secs : 60, wait, sizeof(wait));
    snprintf(msg, sizeof(msg),
             "<p>Wikipedia asked Pollen to slow down. Try again in %s. Pages Pollen already has still work.</p>",
             wait);
    pda_page(w, 503, "Wikipedia is busy", msg);
}

// --- Wikipedia mode (wikipage.h) ---

// The page body in w->out, at least WIKI_PAGE_MAX of it.
static bool wiki_out(wctx *w, wp_buf *b)
{
    if (w->out_cap < WIKI_PAGE_MAX) {
        char *nb = heap_caps_realloc(w->out, WIKI_PAGE_MAX, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (!nb) {
            return false;
        }
        w->out = nb;
        w->out_cap = WIKI_PAGE_MAX;
    }
    wp_buf_init(b, w->out, w->out_cap);
    return true;
}

// Sends the body in w->out (w->out_len) as a page: whole if it fits in a
// part, else split and cached as P12's pages are.
static void wiki_send(wctx *w, const char *title)
{
    size_t limit = (size_t)webproxy_page_kb() * 1024 - 1024;
    if (w->out_len > limit) {
        page *p = build_page(w, 0, title);
        if (!p) {
            set_error("wikipedia: out of memory for the page");
            pda_page(w, 503, "Out of memory", "<p>Pollen ran out of memory for this page.</p>");
            return;
        }
        page_add(p);
        send_part(w, p, 1, 200);
        page_put(p);
        return;
    }
    char esc[400], head[480];
    web_escape(title, esc, sizeof(esc));
    int hl = snprintf(head, sizeof(head), "<html><head><title>%s</title></head><body>\n", esc);
    static const char tail[] = "</body></html>\n";
    long long len = hl + (long long)w->out_len + (long long)sizeof(tail) - 1;
    if (pda_head(w, 200, "text/html; charset=windows-1252", len, "Cache-Control: no-cache\r\n")) {
        (void)(pda_send(w, head, (size_t)hl) && pda_send(w, w->out, w->out_len) && pda_send(w, tail, sizeof(tail) - 1));
    }
}

// The browser goes on to abs, rewritten for the mode.
static void wiki_redirect(wctx *w, const char *abs)
{
    // "Location: " + the address + CRLF, all in w->tmp.
    char *loc = w->tmp + 10;
    size_t room = sizeof(w->tmp) - 40;
    if (!urlx_rewrite(abs, w->mode, loc, room)) {
        pda_page(w, 400, "Bad address", "<p>That address doesn't work.</p>");
        return;
    }
    memcpy(w->tmp, "Location: ", 10);
    strcat(w->tmp, "\r\nCache-Control: no-cache\r\n");
    pda_head(w, 302, "text/html", 0, w->tmp);
}

// Where an API reply's body goes, inflated if it came gzipped.
typedef struct {
    jx *j;
    size_t total;           // JSON bytes
    bool stop;              // the reader stopped, or the reply is too big
} api_sink;

static void api_take(api_sink *k, const uint8_t *data, size_t n)
{
    if (k->stop) {
        return;
    }
    k->total += n;
    if (k->total > RAW_MAX || !jx_feed(k->j, data, n)) {
        k->stop = true;
    }
}

static void api_inflated(void *user, const uint8_t *data, size_t n)
{
    api_take(user, data, n);
}

// GETs a Wikipedia API address and reads the JSON body into j. Returns
// the HTTP status, or -1 with why set. One call at a time, as Wikimedia
// asks. Asks for gzip and inflates it as it comes; a reply sent as it is
// is read as it is.
static int api_get(wctx *w, const char *url, jx *j, fail *why)
{
    reply *r = &w->r;
    int status = -1;
    bool tls = false;
    xSemaphoreTake(wiki->api, portMAX_DELAY);
    if (wm_wait()) {
        xSemaphoreGive(wiki->api);
        return 429;
    }
    int64_t t0 = now_ms();
    r->end = t0 + FETCH_MS;
    snprintf(w->api, sizeof(w->api), "%s", url);
    w->json = true;
    w->gzip_ok = true;
    if (site_open(w, w->api, &r->c, &tls, why)) {
        r->tls = tls;
        if (!send_request(w, r, w->api, false, NULL, 0)) {
            why->e = TLS_ERR_CONNECT;
            why->text = "couldn't send the request";
        } else if (read_head(w, r, why)) {
            status = r->status;
            if (status == 429) {
                wm_hold(w->host, r->retry);
            }
            api_sink k = {.j = j};
            // tinfl's state and 32 KB dictionary, in PSRAM.
            gz *z = r->gzip ? heap_caps_malloc(sizeof(gz), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) : NULL;
            if (r->gzip && !z) {
                status = -1;
                why->e = TLS_ERR_TLS;
                why->text = "out of memory";
            } else {
                if (z) {
                    gz_init(z, api_inflated, &k);
                }
                size_t raw = 0;
                int n;
                while (!k.stop && (n = body_read(r, w->head, w->io, sizeof(w->io))) > 0) {
                    raw += (size_t)n;
                    if (z) {
                        if (!gz_feed(z, w->io, (size_t)n)) {
                            break;
                        }
                    } else {
                        api_take(&k, w->io, (size_t)n);
                    }
                    if (pda_gone(w)) {
                        break;
                    }
                }
                // A 200 gzip reply that is broken or cut short (and not
                // stopped by its reader) is an error; other statuses
                // keep theirs, like a 429 with no body.
                if (z && !k.stop && status == 200 && !gz_done(z)) {
                    ESP_LOGW(TAG, "%s: gzip reply %s", w->host, z->error ? z->error : "cut short");
                    status = -1;
                    why->e = TLS_ERR_TLS;
                    why->text = z->error ? "bad gzip reply" : "reply cut short";
                }
                ESP_LOGI(TAG, "%s: status %d, %u bytes%s, %u JSON, in %d ms", w->host, r->status, (unsigned)raw,
                         z ? " gzip" : "", (unsigned)k.total, (int)(now_ms() - t0));
                heap_caps_free(z);
            }
        }
        conn_close(&r->c);
    }
    w->json = false;
    w->gzip_ok = false;
    xSemaphoreGive(wiki->api);
    // Cookies from API calls stay here.
    w->setc_len = 0;
    w->setc[0] = 0;
    return status;
}

// A short page for an API call that went wrong.
static void api_error(wctx *w, int status, const fail *why)
{
    if (status < 0) {
        error_page(w, w->host, why->e, why->text);
    } else if (status == 429) {
        slow_page(w);
    } else {
        char msg[96];
        snprintf(msg, sizeof(msg), "<p>Wikipedia answered with status %d.</p>", status);
        set_error("%s: status %d", w->host, status);
        pda_page(w, 502, "Wikipedia error", msg);
    }
}

// Remembers a listed language as the last one used.
static void wiki_use_lang(const char *lang)
{
    if (!wp_lang_listed(lang)) {
        return;
    }
    xSemaphoreTake(wiki->lock, portMAX_DELAY);
    if (strcmp(wiki->lang, lang)) {
        snprintf(wiki->lang, sizeof(wiki->lang), "%s", lang);
        wiki->dirty = true;
    }
    xSemaphoreGive(wiki->lock);
}

static void wiki_portal(wctx *w, const char *lang, const char *note)
{
    wp_buf b;
    if (!wiki_out(w, &b)) {
        pda_page(w, 503, "Out of memory", "<p>Pollen ran out of memory for this page.</p>");
        return;
    }
    wp_ctx c = {.mode = w->mode, .lang = lang};
    wp_portal_page(&c, note, &b);
    w->out_len = b.len;
    wiki_send(w, b.title);
}

static void wiki_history(wctx *w, const char *lang, bool clear)
{
    wp_buf b;
    if (!wiki_out(w, &b)) {
        pda_page(w, 503, "Out of memory", "<p>Pollen ran out of memory for this page.</p>");
        return;
    }
    wp_ctx c = {.mode = w->mode, .lang = lang};
    xSemaphoreTake(wiki->lock, portMAX_DELAY);
    if (clear && wiki->hist.n) {
        wiki->hist.n = 0;
        wiki->dirty = true;
    }
    wp_hist_page(&wiki->hist, &c, &b);
    xSemaphoreGive(wiki->lock);
    w->out_len = b.len;
    wiki_send(w, b.title);
}

// Today's feed for lang, from the cache while the day lasts.
static void wiki_feed(wctx *w, const char *lang)
{
    time_t now = time(NULL);
    struct tm tm;
    localtime_r(&now, &tm);
    if (tm.tm_year < 120) {
        wiki_portal(w, lang, "Pollen's clock isn't set yet, so there's no feed for today.");
        return;
    }
    int ymd = (tm.tm_year + 1900) * 10000 + (tm.tm_mon + 1) * 100 + tm.tm_mday;
    // A cached page for today goes out from w->out like a new one.
    bool hit = false;
    char title[128] = "";
    xSemaphoreTake(wiki->lock, portMAX_DELAY);
    for (int i = 0; i < WIKI_FEEDS; i++) {
        feed_entry *e = &wiki->feeds[i];
        if (e->body && e->ymd == ymd && e->mode == (uint8_t)w->mode && !strcmp(e->lang, lang)) {
            wp_buf b;
            if (wiki_out(w, &b) && e->len < w->out_cap) {
                memcpy(w->out, e->body, e->len);
                w->out_len = e->len;
                memcpy(title, e->title, sizeof(title));
                e->used = ++wiki->tick;
                hit = true;
            }
            break;
        }
    }
    xSemaphoreGive(wiki->lock);
    if (hit) {
        wiki_send(w, title);
        return;
    }
    static const char *const months[] = {"January", "February", "March",     "April",   "May",      "June",
                                         "July",    "August",   "September", "October", "November", "December"};
    snprintf(w->next, sizeof(w->next), "https://%s.wikipedia.org/api/rest_v1/feed/featured/%04d/%02d/%02d", lang,
             tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday);
    wp_feed *f = &w->wk.feed;
    wp_feed_init(f);
    fail why = {TLS_ERR_CONNECT, ""};
    int status = api_get(w, w->next, &f->j, &why);
    if (status == 404 || (status == 200 && wp_feed_empty(f))) {
        wiki_portal(w, lang, "Wikipedia has no feed for this language today.");
        return;
    }
    if (status != 200) {
        api_error(w, status, &why);
        return;
    }
    if (!jx_finish(&f->j)) {
        // What came is still worth showing; it isn't kept.
        ESP_LOGW(TAG, "%s: feed reply cut short or bad at byte %u", w->host, (unsigned)f->j.pos);
    }
    wp_buf b;
    if (!wiki_out(w, &b)) {
        pda_page(w, 503, "Out of memory", "<p>Pollen ran out of memory for this page.</p>");
        return;
    }
    char date[40];
    snprintf(date, sizeof(date), "%d %s %d", tm.tm_mday, months[tm.tm_mon], tm.tm_year + 1900);
    wp_ctx c = {.mode = w->mode, .lang = lang};
    wp_feed_page(f, &c, date, &b);
    w->out_len = b.len;
    if (f->j.done && !f->j.err) {
        char *copy = heap_caps_malloc(b.len ? b.len : 1, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (copy) {
            memcpy(copy, w->out, b.len);
            xSemaphoreTake(wiki->lock, portMAX_DELAY);
            // Into an empty slot, one from another day, or the least used.
            feed_entry *e = &wiki->feeds[0];
            for (int i = 0; i < WIKI_FEEDS; i++) {
                feed_entry *x = &wiki->feeds[i];
                if (!x->body || x->ymd != ymd) {
                    e = x;
                    break;
                }
                if (x->used < e->used) {
                    e = x;
                }
            }
            char *old = e->body;
            snprintf(e->lang, sizeof(e->lang), "%s", lang);
            e->mode = (uint8_t)w->mode;
            e->ymd = ymd;
            memcpy(e->title, b.title, sizeof(e->title));
            e->body = copy;
            e->len = b.len;
            e->used = ++wiki->tick;
            xSemaphoreGive(wiki->lock);
            heap_caps_free(old);
        }
    }
    wiki_send(w, b.title);
}

static void wiki_to_article(wctx *w, const char *lang, const char *title)
{
    if (!wp_article_url(lang, title, strlen(title), w->next, sizeof(w->next))) {
        pda_page(w, 400, "Bad address", "<p>That title is too long.</p>");
        return;
    }
    wiki_redirect(w, w->next);
}

static void wiki_search(wctx *w, const char *lang, const char *words, bool fulltext)
{
    if (!*words) {
        wiki_portal(w, lang, NULL);
        return;
    }
    char q[WP_TITLE_MAX * 3 + 1];
    if (!urlx_qenc(words, strlen(words), q, sizeof(q))) {
        pda_page(w, 400, "Too long", "<p>That search is too long.</p>");
        return;
    }
    fail why = {TLS_ERR_CONNECT, ""};
    // An exact title goes straight to its article. '|' would ask for more than one.
    if (!fulltext && !strchr(words, '|')) {
        snprintf(w->next, sizeof(w->next),
                 "https://%s.wikipedia.org/w/api.php?action=query&titles=%s&redirects=1&format=json&formatversion=2",
                 lang, q);
        wp_query *qr = &w->wk.query;
        wp_query_init(qr);
        int status = api_get(w, w->next, &qr->j, &why);
        if (status < 0 || status == 429) {
            api_error(w, status, &why);
            return;
        }
        if (status == 200 && qr->any && !qr->missing && qr->title[0]) {
            char title[WP_TITLE_MAX];
            memcpy(title, qr->title, sizeof(title));
            wiki_to_article(w, lang, title);
            return;
        }
    }
    snprintf(w->next, sizeof(w->next),
             "https://%s.wikipedia.org/w/api.php?action=query&generator=search&gsrsearch=%s&gsrnamespace=0"
             "&gsrlimit=20&gsrprop=snippet&format=json&formatversion=2",
             lang, q);
    wp_search *s = &w->wk.search;
    wp_search_init(s);
    int status = api_get(w, w->next, &s->j, &why);
    if (status != 200) {
        api_error(w, status, &why);
        return;
    }
    wp_buf b;
    if (!wiki_out(w, &b)) {
        pda_page(w, 503, "Out of memory", "<p>Pollen ran out of memory for this page.</p>");
        return;
    }
    wp_ctx c = {.mode = w->mode, .lang = lang};
    wp_search_page(s, &c, words, &b);
    w->out_len = b.len;
    wiki_send(w, b.title);
}

static void wiki_random(wctx *w, const char *lang)
{
    snprintf(w->next, sizeof(w->next),
             "https://%s.wikipedia.org/w/api.php?action=query&generator=random&grnnamespace=0&format=json"
             "&formatversion=2",
             lang);
    wp_query *qr = &w->wk.query;
    wp_query_init(qr);
    fail why = {TLS_ERR_CONNECT, ""};
    int status = api_get(w, w->next, &qr->j, &why);
    if (status != 200 || !qr->any || !qr->title[0]) {
        api_error(w, status == 200 ? 502 : status, &why);
        return;
    }
    char title[WP_TITLE_MAX];
    memcpy(title, qr->title, sizeof(title));
    wiki_to_article(w, lang, title);
}

// What title is in lang: 1 its main page, 0 another article, -1 a page in
// another namespace. Other languages than English ask siteinfo once for
// the main page and namespace names and keep them; if that fails, English
// names apply and the title isn't the main page, until WIKI_INFO_RETRY_MS
// has passed.
static int wiki_title_kind(wctx *w, const char *lang, const char *title)
{
    if (!strcmp(lang, "en")) {
        return !wp_title_is_article(title, NULL) ? -1 : wp_same_title(title, "Main Page");
    }
    for (int pass = 0; pass < 2; pass++) {
        int kind = -2;
        xSemaphoreTake(wiki->lock, portMAX_DELAY);
        for (int i = 0; i < WIKI_MAINS && kind == -2; i++) {
            if (!strcmp(wiki->mains[i].lang, lang)) {
                if (wiki->mains[i].title[0]) {
                    kind = !wp_title_is_article(title, &wiki->mains[i].ns) ? -1
                                                                          : wp_same_title(title, wiki->mains[i].title);
                } else if (now_ms() < wiki->mains[i].retry_ms) {
                    kind = !wp_title_is_article(title, NULL) ? -1 : 0;
                }
            }
        }
        xSemaphoreGive(wiki->lock);
        if (kind != -2 || pass) {
            return kind == -2 ? 0 : kind;
        }
        snprintf(w->next, sizeof(w->next),
                 "https://%s.wikipedia.org/w/api.php?action=query&meta=siteinfo"
                 "&siprop=general%%7Cnamespaces%%7Cnamespacealiases&format=json&formatversion=2",
                 lang);
        wp_query *qr = &w->wk.query;
        wp_query_init(qr);
        fail why = {TLS_ERR_CONNECT, ""};
        bool ok = api_get(w, w->next, &qr->j, &why) == 200 && qr->mainpage[0];
        xSemaphoreTake(wiki->lock, portMAX_DELAY);
        int at = -1;
        for (int i = 0; i < WIKI_MAINS && at < 0; i++) {
            if (!strcmp(wiki->mains[i].lang, lang)) {
                at = i;
            }
        }
        if (at < 0) {
            at = wiki->next_main;
            wiki->next_main = (at + 1) % WIKI_MAINS;
        }
        snprintf(wiki->mains[at].lang, sizeof(wiki->mains[at].lang), "%s", lang);
        wiki->mains[at].title[0] = 0;
        wiki->mains[at].retry_ms = now_ms() + WIKI_INFO_RETRY_MS;
        if (ok) {
            memcpy(wiki->mains[at].title, qr->mainpage, sizeof(qr->mainpage));
            wiki->mains[at].ns = qr->ns;
        }
        xSemaphoreGive(wiki->lock);
    }
    return 0;
}

// --- Articles (wikiart.h) ---
//
// One action=parse call brings an article's whole wikitext and its
// sections; it is kept (WIKI_ARTS) so other sections need no call. An
// action=query call brings the lead picture and the other languages
// together, only for the first page with pictures on or for the languages
// page. Made pages are kept too (WIKI_SECS), so Next, Previous and Back
// cost nothing.

static void *ps_grow(void *p, size_t n)
{
    return heap_caps_realloc(p, n ? n : 1, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
}

static void *ps_alloc(size_t n)
{
    return heap_caps_malloc(n ? n : 1, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
}

// w->out with room for size bytes, WIKI_PAGE_MAX to OUT_MAX.
static bool wiki_out_size(wctx *w, wp_buf *b, size_t size)
{
    size = size < WIKI_PAGE_MAX ? WIKI_PAGE_MAX : size > OUT_MAX ? OUT_MAX : size;
    if (w->out_cap < size) {
        char *nb = ps_grow(w->out, size);
        if (!nb) {
            return false;
        }
        w->out = nb;
        w->out_cap = size;
    }
    wp_buf_init(b, w->out, w->out_cap);
    return true;
}

static void oom_page(wctx *w)
{
    set_error("wikipedia: out of memory for the page");
    pda_page(w, 503, "Out of memory", "<p>Pollen ran out of memory for this page.</p>");
}

static void wiki_hist_add(const char *lang, const char *title)
{
    xSemaphoreTake(wiki->lock, portMAX_DELAY);
    if (wp_hist_add(&wiki->hist, lang, title)) {
        wiki->dirty = true;
    }
    xSemaphoreGive(wiki->lock);
}

static void art_free(wiki_art *e)
{
    heap_caps_free(e->a.text);
    heap_caps_free(e->a.sec);
    heap_caps_free(e->langs);
    heap_caps_free(e);
}

// The kept article, with a reference taken, or NULL.
static wiki_art *art_get(const char *lang, const char *title)
{
    wiki_art *found = NULL;
    xSemaphoreTake(wiki->lock, portMAX_DELAY);
    for (int i = 0; i < WIKI_ARTS && !found; i++) {
        wiki_art *e = wiki->arts[i];
        if (e && !strcmp(e->lang, lang) &&
            (wp_same_title(e->a.title, title) || (e->a.from[0] && wp_same_title(e->a.from, title)))) {
            e->refs++;
            e->used = ++wiki->tick;
            found = e;
        }
    }
    xSemaphoreGive(wiki->lock);
    return found;
}

// Drops a reference; the last one frees an article no longer kept.
static void art_put(wiki_art *e)
{
    xSemaphoreTake(wiki->lock, portMAX_DELAY);
    bool kept = false;
    for (int i = 0; i < WIKI_ARTS; i++) {
        kept |= wiki->arts[i] == e;
    }
    bool last = --e->refs == 0;
    xSemaphoreGive(wiki->lock);
    if (last && !kept) {
        art_free(e);
    }
}

// Keeps e (refs 1, the caller's), dropping the least recently used ones
// until the wikitext fits WIKI_ARTS_BYTES.
static void art_keep(wiki_art *e)
{
    wiki_art *drop[WIKI_ARTS];
    int nd = 0;
    xSemaphoreTake(wiki->lock, portMAX_DELAY);
    e->used = ++wiki->tick;
    for (;;) {
        size_t bytes = e->a.cap;
        int lru = -1, empty = -1;
        for (int i = 0; i < WIKI_ARTS; i++) {
            wiki_art *o = wiki->arts[i];
            if (!o) {
                empty = i;
                continue;
            }
            bytes += o->a.cap;
            if (lru < 0 || o->used < wiki->arts[lru]->used) {
                lru = i;
            }
        }
        if (empty >= 0 && bytes <= WIKI_ARTS_BYTES) {
            wiki->arts[empty] = e;
            break;
        }
        if (lru < 0) {
            break;      // too big to keep; the caller's art_put frees it
        }
        wiki_art *o = wiki->arts[lru];
        wiki->arts[lru] = NULL;
        // One in use is freed by its last art_put.
        if (!o->refs) {
            drop[nd++] = o;
        }
    }
    xSemaphoreGive(wiki->lock);
    for (int i = 0; i < nd; i++) {
        art_free(drop[i]);
    }
}

typedef struct {
    const char *lang, *title;
    int section;
    bool full;
    uint8_t mode, pics;
    uint16_t width;
} sec_key;

// Under wiki->lock.
static wiki_sec *sec_find(const sec_key *k)
{
    for (int i = 0; i < WIKI_SECS; i++) {
        wiki_sec *s = &wiki->secs[i];
        if (s->body && !strcmp(s->lang, k->lang) && s->section == k->section && s->full == k->full &&
            s->mode == k->mode &&
            s->pics == k->pics && s->width == k->width &&
            (wp_same_title(s->title, k->title) || (s->from[0] && wp_same_title(s->from, k->title)))) {
            return s;
        }
    }
    return NULL;
}

// Sends a kept page; false if there's none. canon gets Wikipedia's title.
static bool sec_serve(wctx *w, const sec_key *k, char canon[WP_TITLE_MAX])
{
    xSemaphoreTake(wiki->lock, portMAX_DELAY);
    wiki_sec *s = sec_find(k);
    size_t len = s ? s->len : 0;
    xSemaphoreGive(wiki->lock);
    wp_buf b;
    if (!s || !wiki_out_size(w, &b, len)) {
        return false;
    }
    char title[128];
    xSemaphoreTake(wiki->lock, portMAX_DELAY);
    s = sec_find(k);
    bool ok = s && s->len <= w->out_cap;
    if (ok) {
        memcpy(w->out, s->body, s->len);
        w->out_len = s->len;
        memcpy(title, s->page_title, sizeof(title));
        memcpy(canon, s->title, WP_TITLE_MAX);
        s->used = ++wiki->tick;
    }
    xSemaphoreGive(wiki->lock);
    if (ok) {
        wiki_send(w, title);
    }
    return ok;
}

// Keeps the page just made (b) for a, dropping the least recently used
// ones to stay in WIKI_SECS_BYTES.
static void sec_keep(const sec_key *k, const wa_article *a, const wp_buf *b)
{
    if (b->full || b->len > WIKI_SEC_ONE_MAX) {
        return;
    }
    char *body = ps_alloc(b->len);
    if (!body) {
        return;
    }
    memcpy(body, b->buf, b->len);
    char *drop[WIKI_SECS];
    int nd = 0;
    xSemaphoreTake(wiki->lock, portMAX_DELAY);
    wiki_sec *s = sec_find(k);
    if (s) {
        drop[nd++] = s->body;
        s->body = NULL;
    }
    for (;;) {
        size_t bytes = b->len;
        int lru = -1, empty = -1;
        for (int i = 0; i < WIKI_SECS; i++) {
            wiki_sec *o = &wiki->secs[i];
            if (!o->body) {
                empty = i;
                continue;
            }
            bytes += o->len;
            if (lru < 0 || o->used < wiki->secs[lru].used) {
                lru = i;
            }
        }
        if (empty >= 0 && bytes <= WIKI_SECS_BYTES) {
            s = &wiki->secs[empty];
            break;
        }
        drop[nd++] = wiki->secs[lru].body;
        wiki->secs[lru].body = NULL;
    }
    snprintf(s->lang, sizeof(s->lang), "%s", k->lang);
    memcpy(s->title, a->title, sizeof(s->title));
    memcpy(s->from, a->from, sizeof(s->from));
    s->section = k->section;
    s->full = k->full;
    s->mode = k->mode;
    s->pics = k->pics;
    s->width = k->width;
    memcpy(s->page_title, b->title, sizeof(s->page_title));
    s->body = body;
    s->len = b->len;
    s->used = ++wiki->tick;
    xSemaphoreGive(wiki->lock);
    for (int i = 0; i < nd; i++) {
        heap_caps_free(drop[i]);
    }
}

// The picture and languages call for title. False with the error page
// sent, unless quiet.
static bool art_query(wctx *w, const char *lang, const char *title, wa_query *aq, bool quiet)
{
    char q[WP_TITLE_MAX * 3 + 1];
    if (!urlx_qenc(title, strlen(title), q, sizeof(q))) {
        if (!quiet) {
            pda_page(w, 400, "Bad address", "<p>That title is too long.</p>");
        }
        return false;
    }
    snprintf(w->next, sizeof(w->next),
             "https://%s.wikipedia.org/w/api.php?action=query&prop=pageimages|langlinks&piprop=thumbnail"
             "&pithumbsize=%u&lllimit=max&llprop=langname&llinlanguagecode=%s&redirects=1&formatversion=2"
             "&format=json&titles=%s",
             lang, (unsigned)pic_width, lang, q);
    wa_query_init(aq, ps_grow);
    fail why = {TLS_ERR_CONNECT, ""};
    int status = api_get(w, w->next, &aq->j, &why);
    if (status != 200) {
        heap_caps_free(aq->langs);
        aq->langs = NULL;
        if (!quiet) {
            api_error(w, status, &why);
        }
        return false;
    }
    return true;
}

// The languages page for an article not kept: only the query call.
static void wiki_langs_only(wctx *w, const char *lang, const char *title)
{
    wa_query *aq = &w->wk.aq;
    if (!art_query(w, lang, title, aq, false)) {
        return;
    }
    wp_buf b;
    if (wiki_out(w, &b)) {
        wp_ctx c = {.mode = w->mode, .lang = lang};
        wa_langs_page(title, aq->langs ? aq->langs : "", aq->langs_len, &c, &b);
        w->out_len = b.len;
        wiki_send(w, b.title);
    } else {
        oom_page(w);
    }
    heap_caps_free(aq->langs);
    aq->langs = NULL;
}

// The article, with its wikitext and sections: kept, or fetched and kept.
// NULL with a page sent.
static wiki_art *art_fetch(wctx *w, const char *lang, const char *title)
{
    wiki_art *e = art_get(lang, title);
    if (e) {
        return e;
    }
    char q[WP_TITLE_MAX * 3 + 1];
    if (!urlx_qenc(title, strlen(title), q, sizeof(q))) {
        pda_page(w, 400, "Bad address", "<p>That title is too long.</p>");
        return NULL;
    }
    snprintf(w->next, sizeof(w->next),
             "https://%s.wikipedia.org/w/api.php?action=parse&page=%s&prop=sections|wikitext&redirects=1"
             "&formatversion=2&format=json",
             lang, q);
    wa_article *a = &w->wk.art;
    wa_article_init(a, ps_grow, WIKI_TEXT_MAX);
    fail why = {TLS_ERR_CONNECT, ""};
    int status = api_get(w, w->next, &a->j, &why);
    // A missing article comes as an error in a 200 or 404 reply.
    bool err = a->error[0] || !a->title[0];
    if ((status == 200 || (status == 404 && a->error[0])) && err) {
        wp_buf b;
        if (wiki_out(w, &b)) {
            wp_ctx c = {.mode = w->mode, .lang = lang};
            wa_error_page(title, a->error[0] ? a->error : "nothing", a->info, &c, &b);
            w->out_len = b.len;
            wiki_send(w, b.title);
        } else {
            oom_page(w);
        }
    } else if (status != 200) {
        api_error(w, status, &why);
    } else if (a->oom || !(e = heap_caps_calloc(1, sizeof(wiki_art), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT))) {
        oom_page(w);
    }
    if (!e) {
        heap_caps_free(a->text);
        heap_caps_free(a->sec);
        return NULL;
    }
    wa_locate(a);
    // Sections with no text are left out of Previous, Next and the contents.
    wa_mem m = {.wsize = wt_work_size(WA_EMPTY_MAX), .ibsize = WIKI_IB_SIZE};
    m.work = ps_alloc(m.wsize);
    m.ib = ps_alloc(m.ibsize);
    if (m.work && m.ib) {
        wp_ctx c = {.mode = w->mode, .lang = lang};
        wa_mark_empty(a, &c, &m);
    }
    heap_caps_free(m.work);
    heap_caps_free(m.ib);
    e->a = *a;
    snprintf(e->lang, sizeof(e->lang), "%s", lang);
    e->refs = 1;
    art_keep(e);
    return e;
}

// An article's first page (section 0), section page or languages page.
static void wiki_article(wctx *w, const char *lang, const char *title, int section, bool langs)
{
    bool pics = pictures != WEBPROXY_PICTURES_OFF;
    sec_key k = {.lang = lang, .title = title, .section = section, .mode = (uint8_t)w->mode, .pics = pics,
                 .width = pics ? pic_width : 0};
    char canon[WP_TITLE_MAX];
    if (!langs && sec_serve(w, &k, canon)) {
        wiki_hist_add(lang, canon);
        return;
    }
    // The languages page needs no wikitext: an article not kept takes only
    // the query call.
    wiki_art *e = langs ? art_get(lang, title) : art_fetch(w, lang, title);
    if (!e) {
        if (langs) {
            wiki_langs_only(w, lang, title);
        }
        return;
    }
    const wa_article *a = &e->a;
    if (section > a->nsec) {
        section = 0;
        k.section = 0;
    }
    wp_ctx c = {.mode = w->mode, .lang = lang};
    // The picture (or languages) call, once per article and width.
    xSemaphoreTake(wiki->lock, portMAX_DELAY);
    bool ask = (section == 0 && pics && (!e->asked || e->thumb_w != pic_width)) || (langs && !e->asked);
    xSemaphoreGive(wiki->lock);
    bool keep = true;
    if (ask) {
        wa_query *aq = &w->wk.aq;
        if (art_query(w, lang, a->title, aq, !langs)) {
            xSemaphoreTake(wiki->lock, portMAX_DELAY);
            memcpy(e->thumb, aq->thumb, sizeof(e->thumb));
            e->thumb_w = pic_width;
            if (!e->langs && aq->has_langs) {
                e->langs = aq->langs;
                e->langs_len = aq->langs_len;
                aq->langs = NULL;
            }
            e->asked = true;
            xSemaphoreGive(wiki->lock);
            heap_caps_free(aq->langs);
            aq->langs = NULL;
        } else if (langs) {
            art_put(e);
            return;
        } else {
            // Without its picture this time; not kept, so it comes later.
            keep = false;
        }
    }
    wp_buf b;
    if (langs) {
        if (wiki_out(w, &b)) {
            wa_langs_page(a->title, e->langs ? e->langs : "", e->langs_len, &c, &b);
            w->out_len = b.len;
            wiki_hist_add(lang, a->title);
            wiki_send(w, b.title);
        } else {
            oom_page(w);
        }
        art_put(e);
        return;
    }
    // The section's text: in the kept wikitext, or asked for alone when the
    // article was too long to keep whole.
    const char *t = NULL;
    size_t n = 0;
    wa_article *alone = NULL;
    if (section == 0) {
        if (!wa_section_text(a, 0, &t, &n)) {
            n = a->len;
        }
    } else if (!wa_section_text(a, section, &t, &n)) {
        char q[WP_TITLE_MAX * 3 + 1];
        if (!urlx_qenc(a->title, strlen(a->title), q, sizeof(q))) {
            pda_page(w, 400, "Bad address", "<p>That title is too long.</p>");
            art_put(e);
            return;
        }
        snprintf(w->next, sizeof(w->next),
                 "https://%s.wikipedia.org/w/api.php?action=parse&page=%s&prop=wikitext&section=%u"
                 "&formatversion=2&format=json",
                 lang, q, (unsigned)a->sec[section - 1].index);
        alone = &w->wk.art;
        wa_article_init(alone, ps_grow, WIKI_TEXT_MAX);
        fail why = {TLS_ERR_CONNECT, ""};
        int status = api_get(w, w->next, &alone->j, &why);
        if (status != 200 || alone->error[0] || alone->oom) {
            if (status == 200) {
                pda_page(w, 502, "Wikipedia error", "<p>Wikipedia couldn't give this section.</p>");
            } else {
                api_error(w, status, &why);
            }
            heap_caps_free(alone->text);
            heap_caps_free(alone->sec);
            art_put(e);
            return;
        }
        t = alone->text ? alone->text : "";
        n = wa_own_part(t, alone->len);
    }
    wa_mem m = {.wsize = wt_work_size(n), .ibsize = WIKI_IB_SIZE};
    if (m.wsize > WIKI_WORK_MAX) {
        m.wsize = WIKI_WORK_MAX;    // the converter ends with a note when it runs out
    }
    m.work = ps_alloc(m.wsize);
    m.ib = ps_alloc(m.ibsize);
    if (m.work && m.ib && wiki_out_size(w, &b, 2 * n + (size_t)a->nsec * 400 + 32768)) {
        if (section == 0) {
            // A copy: another worker may change e->thumb.
            xSemaphoreTake(wiki->lock, portMAX_DELAY);
            memcpy(w->api, e->thumb, sizeof(w->api));
            xSemaphoreGive(wiki->lock);
            wa_first_page(a, &c, pics && w->api[0] ? w->api : NULL, !pics, &m, &b);
        } else {
            wa_section_page(a, section, t, n, &c, !pics, &m, &b);
        }
        w->out_len = b.len;
        if (keep) {
            sec_keep(&k, a, &b);
        }
        wiki_hist_add(lang, a->title);
        wiki_send(w, b.title);
    } else {
        oom_page(w);
    }
    heap_caps_free(m.work);
    heap_caps_free(m.ib);
    if (alone) {
        heap_caps_free(alone->text);
        heap_caps_free(alone->sec);
    }
    art_put(e);
}

// Section k of an article (0 the lead) as Wikipedia's HTML through the
// filter with the Wikipedia drop list: one action=parse&prop=text call,
// the page kept as the others are.
static void wiki_full(wctx *w, const char *lang, const char *title, int k)
{
    bool pics = pictures != WEBPROXY_PICTURES_OFF;
    sec_key key = {.lang = lang, .title = title, .section = k, .full = true, .mode = (uint8_t)w->mode, .pics = pics,
                   .width = pics ? pic_width : 0};
    char canon[WP_TITLE_MAX];
    if (sec_serve(w, &key, canon)) {
        wiki_hist_add(lang, canon);
        return;
    }
    wiki_art *e = art_fetch(w, lang, title);
    if (!e) {
        return;
    }
    const wa_article *a = &e->a;
    if (k > a->nsec) {
        k = 0;
        key.section = 0;
    }
    char q[WP_TITLE_MAX * 3 + 1];
    if (!urlx_qenc(a->title, strlen(a->title), q, sizeof(q))) {
        pda_page(w, 400, "Bad address", "<p>That title is too long.</p>");
        art_put(e);
        return;
    }
    snprintf(w->next, sizeof(w->next),
             "https://%s.wikipedia.org/w/api.php?action=parse&page=%s&section=%u&prop=text&disableeditsection=1"
             "&disablelimitreport=1&formatversion=2&format=json",
             lang, q, k ? (unsigned)a->sec[k - 1].index : 0u);
    wp_buf b;
    if (!wiki_out_size(w, &b, WIKI_FULL_MAX)) {
        oom_page(w);
        art_put(e);
        return;
    }
    wp_ctx c = {.mode = w->mode, .lang = lang};
    wa_full *x = &w->wk.full;
    wa_full_start(x, &w->filt, a, k, &c, pics, pic_width, &b);
    fail why = {TLS_ERR_CONNECT, ""};
    int status = api_get(w, w->next, &x->j, &why);
    if (status == 200 && (x->error[0] || !x->any)) {
        pda_page(w, 502, "Wikipedia error", "<p>Wikipedia couldn't give this section.</p>");
    } else if (status != 200) {
        api_error(w, status, &why);
    } else {
        wa_full_end(x, a, k, &c);
        w->out_len = b.len;
        sec_keep(&key, a, &b);
        wiki_hist_add(lang, a->title);
        wiki_send(w, b.title);
    }
    art_put(e);
}

// --- Save: the whole article as a file ---

// A section past the kept wikitext, asked for alone into w->wk.art (free
// while saving: art_fetch is done with it).
typedef struct {
    wctx *w;
    const char *lang;
    bool have;
    int fetched;            // sections fetched alone so far
    int64_t start;          // when the first one was asked for, 0 before
    bool capped;            // stopped at WIKI_SAVE_SECS or WIKI_SAVE_FETCH_MS
} save_fetch;

static void save_fetch_free(save_fetch *f)
{
    if (f->have) {
        heap_caps_free(f->w->wk.art.text);
        heap_caps_free(f->w->wk.art.sec);
        f->have = false;
    }
}

static bool save_fetch_cb(void *user, const wa_article *a, int k, const char **s, size_t *n)
{
    save_fetch *f = user;
    wctx *w = f->w;
    save_fetch_free(f);
    char q[WP_TITLE_MAX * 3 + 1];
    if (!urlx_qenc(a->title, strlen(a->title), q, sizeof(q))) {
        return false;
    }
    if (!f->start) {
        f->start = now_ms();
    }
    if (f->fetched >= WIKI_SAVE_SECS || now_ms() - f->start >= WIKI_SAVE_FETCH_MS) {
        ESP_LOGW(TAG, "save %s: stopped after %d sections fetched alone", a->title, f->fetched);
        f->capped = true;
        return false;
    }
    vTaskDelay(pdMS_TO_TICKS(WIKI_SAVE_GAP_MS));
    if (pda_gone(w)) {
        return false;
    }
    f->fetched++;
    snprintf(w->next, sizeof(w->next),
             "https://%s.wikipedia.org/w/api.php?action=parse&page=%s&prop=wikitext&section=%u"
             "&formatversion=2&format=json",
             f->lang, q, (unsigned)a->sec[k - 1].index);
    wa_article *x = &w->wk.art;
    wa_article_init(x, ps_grow, WIKI_TEXT_MAX);
    f->have = true;
    fail why = {TLS_ERR_CONNECT, ""};
    int status = api_get(w, w->next, &x->j, &why);
    if (status != 200 || x->error[0] || x->oom) {
        ESP_LOGW(TAG, "save %s: section %d: status %d%s", a->title, k, status, x->oom ? ", out of memory" : "");
        return false;
    }
    *s = x->text ? x->text : "";
    *n = wa_own_part(*s, x->len);
    return true;
}

// outbox/name, or outbox/base-N.ext if that's taken, in path. One of
// them that is already size bytes is taken, to be replaced: the same
// article saved again.
static bool outbox_path(const char *name, size_t size, char *path, size_t path_size)
{
    const char *dot = strrchr(name, '.');
    size_t base = dot && dot != name ? (size_t)(dot - name) : strlen(name);
    for (int i = 0; i < 1000; i++) {
        struct stat st;
        if (i) {
            snprintf(path, path_size, STORAGE_OUTBOX "/%.*s-%d%s", (int)base, name, i, name + base);
        } else {
            snprintf(path, path_size, STORAGE_OUTBOX "/%s", name);
        }
        if (stat(path, &st) != 0 || (S_ISREG(st.st_mode) && (size_t)st.st_size == size)) {
            return true;
        }
    }
    return false;
}

typedef struct {
    wctx *w;
    const char *name;
    const uint8_t *data;
    size_t n;
    const wd_doc *d;
} outbox_job;

// On the flash task, holding the drive.
static void outbox_write(void *arg)
{
    outbox_job *o = arg;
    wctx *w = o->w;
    char *path = w->tmp;
    FILE *fp = NULL;
    bool ok = storage_available() && outbox_path(o->name, o->n, path, sizeof(w->tmp)) && (fp = fopen(path, "wb"));
    if (ok && o->data) {
        ok = fwrite(o->data, 1, o->n, fp) == o->n;
    } else if (ok) {
        size_t pos = 0, k;
        while (ok && (k = wd_crlf_next(o->d, &pos, (char *)w->io, sizeof(w->io))) > 0) {
            ok = fwrite(w->io, 1, k, fp) == k;
        }
    }
    if (fp && fclose(fp) != 0) {
        ok = false;
    }
    if (fp && !ok) {
        unlink(path);
    }
    if (ok) {
        ESP_LOGI(TAG, "save: %s in the outbox", path);
    } else {
        ESP_LOGW(TAG, "save %s: couldn't write it to the outbox", o->name);
    }
    storage_refresh_free();
}

// A copy in the outbox, to beam after the call: data, or d's text with
// CRLF when data is NULL, n bytes. Skipped, and logged, when the computer
// has the drive.
static void save_outbox(wctx *w, const char *name, const uint8_t *data, size_t n, const wd_doc *d)
{
    if (!storage_acquire_wait(DRIVE_WAIT_MS)) {
        ESP_LOGW(TAG, "save %s: the computer has the drive, no copy in the outbox", name);
        return;
    }
    outbox_job o = {w, name, data, n, d};
    if (!flash_run(w, outbox_write, &o)) {
        ESP_LOGW(TAG, "save %s: no flash task, no copy in the outbox", name);
    }
    storage_release();
}

// The whole article as a Palm Doc (or with txt a text file) for the
// browser to download, and a copy in the outbox. Sections past the kept
// wikitext are fetched one at a time.
static void wiki_save(wctx *w, const char *lang, const char *title, bool txt)
{
    wiki_art *e = art_fetch(w, lang, title);
    if (!e) {
        return;
    }
    const wa_article *a = &e->a;
    size_t big = 0;
    bool alone = false;
    for (int k = 0; k <= a->nsec; k++) {
        const char *s;
        size_t n;
        if (wa_section_text(a, k, &s, &n)) {
            big = n > big ? n : big;
        } else {
            alone = true;
        }
    }
    if (alone && big < WIKI_SAVE_WORK) {
        big = WIKI_SAVE_WORK;
    }
    wd_mem m = {.m = {.wsize = wt_work_size(big), .ibsize = WIKI_IB_SIZE}, .hsize = 2 * big + 32768};
    m.m.wsize = m.m.wsize > WIKI_WORK_MAX ? WIKI_WORK_MAX : m.m.wsize;
    m.hsize = m.hsize > OUT_MAX ? OUT_MAX : m.hsize;
    m.m.work = ps_alloc(m.m.wsize);
    m.m.ib = ps_alloc(m.m.ibsize);
    m.html = ps_alloc(m.hsize);
    char *text = ps_alloc(WD_TEXT_MAX + WD_SLACK);
    pd_mark *marks = ps_alloc(WD_MARKS_MAX * sizeof(pd_mark));
    uint8_t *pdb = NULL;
    pd_work *pw = NULL;
    size_t size = 0;
    if (!m.m.work || !m.m.ib || !m.html || !text || !marks) {
        oom_page(w);
        goto done;
    }
    int64_t t0 = now_ms();
    wp_ctx c = {.mode = w->mode, .lang = lang};
    wd_doc d;
    wd_init(&d, text, WD_TEXT_MAX + WD_SLACK, marks, WD_MARKS_MAX);
    save_fetch f = {.w = w, .lang = lang};
    bool whole = wd_article(&d, a, &c, &m, save_fetch_cb, &f);
    save_fetch_free(&f);
    // The converter's memory isn't needed for the file.
    heap_caps_free(m.m.work);
    heap_caps_free(m.html);
    m.m.work = m.html = NULL;
    char name[WD_FILE_BASE + 8];
    wd_file_name(a->title, txt ? ".txt" : ".pdb", name, sizeof(name));
    if (!txt) {
        size = pd_max_size(d.len, d.nmarks);
        pdb = ps_alloc(size);
        pw = ps_alloc(sizeof(pd_work));
        if (!pdb || !pw) {
            oom_page(w);
            goto done;
        }
        char db[PD_NAME_MAX + 1];
        wd_db_name(a->title, db);
        time_t now = time(NULL);
        struct tm tm;
        localtime_r(&now, &tm);
        uint32_t pt = pd_time(tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday, tm.tm_hour, tm.tm_min, tm.tm_sec);
        size = pd_build(db, (const uint8_t *)d.buf, d.len, d.marks, d.nmarks, pt, pw, pdb, size);
    } else {
        size = wd_crlf_size(&d);
    }
    ESP_LOGI(TAG, "save %s: %u bytes of text, %d bookmarks, file %u bytes%s%s, in %d ms", name, (unsigned)d.len,
             d.nmarks, (unsigned)size, d.cut ? ", cut" : "", whole ? "" : ", not whole", (int)(now_ms() - t0));
    char extra[WD_FILE_BASE + 96];
    snprintf(extra, sizeof(extra), "Content-Disposition: attachment; filename=%s\r\nCache-Control: no-cache\r\n",
             name);
    bool sent = pda_head(w, 200, txt ? "text/plain; charset=windows-1252" : "application/vnd.palm",
                         (long long)size, extra);
    if (sent && txt) {
        size_t pos = 0, k;
        while (sent && (k = wd_crlf_next(&d, &pos, (char *)w->io, sizeof(w->io))) > 0) {
            sent = pda_send(w, w->io, k);
        }
    } else if (sent) {
        sent = pda_send(w, pdb, size);
    }
    // The copy only of a file that's all there (the fetch cap is a choice;
    // a failed fetch, a 429 or the PDA hanging up mid-way isn't) and that
    // was all sent. A browser may close as soon as it has it all.
    if ((whole || f.capped) && sent) {
        save_outbox(w, name, txt ? NULL : pdb, size, &d);
    } else {
        ESP_LOGW(TAG, "save %s: not whole or not sent, no copy in the outbox", name);
    }
done:
    heap_caps_free(m.m.work);
    heap_caps_free(m.m.ib);
    heap_caps_free(m.html);
    heap_caps_free(text);
    heap_caps_free(marks);
    heap_caps_free(pdb);
    heap_caps_free(pw);
    art_put(e);
}

// Answers w->url itself if it is one of Wikipedia mode's addresses.
static bool wiki_route(wctx *w)
{
    if (!wiki || !wiki_on) {
        return false;
    }
    wp_route *rt = &w->route;
    wp_route_url(w->url, rt);
    if (rt->kind == WR_NONE) {
        return false;
    }
    if (rt->kind == WR_PORTAL && rt->set_lang[0]) {
        wiki_use_lang(rt->set_lang);
    }
    char lang[WP_LANG_MAX + 1];
    if (rt->lang[0]) {
        memcpy(lang, rt->lang, sizeof(lang));
    } else {
        xSemaphoreTake(wiki->lock, portMAX_DELAY);
        memcpy(lang, wiki->lang, sizeof(lang));
        xSemaphoreGive(wiki->lock);
        if (rt->kind == WR_PORTAL && rt->set_lang[0]) {
            memcpy(lang, rt->set_lang, sizeof(lang));
        }
    }
    switch (rt->kind) {
    case WR_PORTAL:
        wiki_portal(w, lang, NULL);
        return true;
    case WR_HISTORY:
        wiki_history(w, lang, rt->clear);
        return true;
    case WR_FEED:
        wiki_use_lang(lang);
        wiki_feed(w, lang);
        return true;
    case WR_SEARCH:
        wiki_use_lang(lang);
        wiki_search(w, lang, rt->text, rt->fulltext);
        return true;
    case WR_RANDOM:
        wiki_use_lang(lang);
        wiki_random(w, lang);
        return true;
    case WR_ARTICLE:
        int kind = wiki_title_kind(w, lang, rt->text);
        if (kind < 0) {
            return false;
        }
        if (kind == 1 && !rt->section && !rt->langs && !rt->full && !rt->save) {
            wiki_use_lang(lang);
            wiki_feed(w, lang);
            return true;
        }
        wiki_use_lang(lang);
        if (rt->save) {
            wiki_save(w, lang, rt->text, rt->save == 't');
        } else if (rt->full) {
            wiki_full(w, lang, rt->text, rt->section);
        } else {
            wiki_article(w, lang, rt->text, rt->section, rt->langs);
        }
        return true;
    default:
        return false;
    }
}

// History and the last language to NVS, at most once a WIKI_SAVE_MS and
// when a call ends: NVS writes stall the flash cache on both cores, which
// IrLAP feels. The write runs on the flash task without the lock; if it
// fails, the history stays dirty for the next time.
typedef struct {
    size_t n;
    const char *lang;
    bool ok;
} hist_job;

static void wiki_hist_write(void *arg)
{
    hist_job *j = arg;
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) == ESP_OK) {
        esp_err_t e = j->n ? nvs_set_blob(h, "wiki_hist", wiki->save_buf, j->n) : nvs_erase_key(h, "wiki_hist");
        j->ok = (e == ESP_OK || e == ESP_ERR_NVS_NOT_FOUND) && nvs_set_str(h, "wiki_lang", j->lang) == ESP_OK &&
                nvs_commit(h) == ESP_OK;
        nvs_close(h);
    }
}

static void wiki_save_if_due(wctx *w)
{
    if (!wiki) {
        return;
    }
    pppserver_state ps;
    pppserver_status(&ps);
    xSemaphoreTake(wiki->lock, portMAX_DELAY);
    bool ended = wiki->was_up && !ps.line;
    wiki->was_up = ps.line;
    if (!wiki->dirty || wiki->saving || (!ended && now_ms() - wiki->saved_ms < WIKI_SAVE_MS)) {
        xSemaphoreGive(wiki->lock);
        return;
    }
    char lang[WP_LANG_MAX + 1];
    memcpy(lang, wiki->lang, sizeof(lang));
    size_t n = wp_hist_save(&wiki->hist, wiki->save_buf, sizeof(wiki->save_buf));
    wiki->dirty = false;
    wiki->saving = true;
    xSemaphoreGive(wiki->lock);

    hist_job j = {n, lang, false};
    flash_run(w, wiki_hist_write, &j);
    bool ok = j.ok;
    xSemaphoreTake(wiki->lock, portMAX_DELAY);
    wiki->saving = false;
    wiki->saved_ms = now_ms();
    if (!ok) {
        wiki->dirty = true;
    }
    xSemaphoreGive(wiki->lock);
    if (!ok) {
        ESP_LOGW(TAG, "couldn't save the Wikipedia history");
    }
}

static bool wiki_init(void)
{
    wiki = heap_caps_calloc(1, sizeof(wiki_state), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!wiki) {
        return false;
    }
    wiki->lock = xSemaphoreCreateMutex();
    wiki->api = xSemaphoreCreateMutex();
    if (!wiki->lock || !wiki->api) {
        if (wiki->lock) {
            vSemaphoreDelete(wiki->lock);
        }
        if (wiki->api) {
            vSemaphoreDelete(wiki->api);
        }
        heap_caps_free(wiki);
        wiki = NULL;
        return false;
    }
    strcpy(wiki->lang, "en");
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READONLY, &h) == ESP_OK) {
        char lang[WP_LANG_MAX + 1];
        size_t n = sizeof(lang);
        if (nvs_get_str(h, "wiki_lang", lang, &n) == ESP_OK && wp_lang_listed(lang)) {
            strcpy(wiki->lang, lang);
        }
        n = sizeof(wiki->save_buf);
        if (nvs_get_blob(h, "wiki_hist", wiki->save_buf, &n) == ESP_OK) {
            wp_hist_load(&wiki->hist, wiki->save_buf, n);
        }
        nvs_close(h);
    }
    ESP_LOGI(TAG, "Wikipedia: %s, %d in history", wiki->lang, wiki->hist.n);
    return true;
}

// Fetches w->url and answers the PDA with it.
static void fetch(wctx *w, bool post, const char *body, size_t blen)
{
    atomic_fetch_add(&fetches, 1);
    atomic_fetch_add(&busy, 1);
    if (!post && !w->raw && wiki_route(w)) {
        atomic_fetch_sub(&busy, 1);
        return;
    }
    reply *r = &w->r;
    r->end = now_ms() + FETCH_MS;
    fail why = {TLS_ERR_CONNECT, ""};
    for (int hop = 0;; hop++) {
        if (pda_gone(w)) {
            break;
        }
        bool tls = false, https, given;
        uint16_t port;
        const char *target;
        size_t tl;
        bool wm = urlx_target(w->url, &https, w->host, &port, &given, &target, &tl) && wa_wikimedia_host(w->host);
        if (wm && wm_wait()) {
            slow_page(w);
            break;
        }
        if (!site_open(w, w->url, &r->c, &tls, &why)) {
            error_page(w, *w->host ? w->host : "page", why.e, why.text);
            break;
        }
        r->tls = tls;
        // Links on a page that came over HTTPS resolve against https.
        if (tls && !strncmp(w->url, "http://", 7)) {
            snprintf(w->next, sizeof(w->next), "https://%s", w->url + 7);
            snprintf(w->url, sizeof(w->url), "%s", w->next);
        }
        if (!send_request(w, r, w->url, post, body, blen)) {
            conn_close(&r->c);
            error_page(w, w->host, TLS_ERR_CONNECT, "couldn't send the request");
            break;
        }
        if (!read_head(w, r, &why)) {
            conn_close(&r->c);
            error_page(w, w->host, why.e, why.text);
            break;
        }
        if (r->status == 429 && wm) {
            conn_close(&r->c);
            wm_hold(w->host, r->retry);
            slow_page(w);
            break;
        }
        if (is_redirect(r->status) && *r->location) {
            conn_close(&r->c);
            if (!urlx_resolve(w->url, r->location, w->next, sizeof(w->next))) {
                error_page(w, w->host, TLS_ERR_BADREQ, "redirect to a bad address");
                break;
            }
            // In proxy mode another host goes back to the browser, so its
            // address and cookies follow; so does anything not http(s), and
            // every redirect of a raw request.
            if (httpx_redirect_out(w->next, w->mode == URLX_PROXY, w->raw, urlx_same_host(w->next, w->url))) {
                // "Location: " + the address + CRLF, all in w->tmp.
                char *loc = w->tmp + 10;
                size_t room = sizeof(w->tmp) - 13;
                if (!urlx_rewrite(w->next, w->mode, loc, room)) {
                    snprintf(loc, room, "%s", w->next);
                }
                memcpy(w->tmp, "Location: ", 10);
                strcat(w->tmp, "\r\n");
                pda_head(w, 302, "text/html", 0, w->tmp);
                break;
            }
            if (hop + 1 >= REDIRECTS) {
                error_page(w, w->host, TLS_ERR_BADREQ, "too many redirects");
                break;
            }
            if (r->status == 303 || ((r->status == 301 || r->status == 302) && post)) {
                post = false;
                blen = 0;
            }
            snprintf(w->url, sizeof(w->url), "%s", w->next);
            continue;
        }
        if (w->raw) {
            serve_pass(w, r);
            conn_close(&r->c);
            break;
        }
        // A reply with no type that starts like a page or a picture is
        // taken as one.
        size_t first = 0;
        bool html = httpx_is_html(r->type);
        bool picture = r->status == 200 && !strncasecmp(r->type, "image/", 6);
        if (!*r->type && r->status != 204 && r->status != 304) {
            int n = body_read(r, w->head, w->io, sizeof(w->io));
            first = n > 0 ? (size_t)n : 0;
            size_t k = 0;
            while (k < first && (w->io[k] == ' ' || w->io[k] == '\n' || w->io[k] == '\r' || w->io[k] == '\t')) {
                k++;
            }
            html = k < first && w->io[k] == '<';
            picture = r->status == 200 && looks_like_picture(w->io, first);
        }
        // serve_html reads on into io, so the first chunk moves aside.
        if (first) {
            memcpy(w->body, w->io, first);
        }
        if (html) {
            serve_html(w, r, (const uint8_t *)w->body, first);
        } else if (picture) {
            serve_picture(w, (const uint8_t *)w->body, first);
        } else {
            serve_raw(w, r, (const uint8_t *)w->body, first);
        }
        conn_close(&r->c);
        break;
    }
    atomic_fetch_sub(&busy, 1);
}

// --- Requests ---

static void landing(wctx *w)
{
    if (!proxy_on) {
        pda_page(w, 503, "Web proxy off", "<p>The web proxy is off. Turn it on in Pollen's settings.</p>");
        return;
    }
    pda_page(w, 200, "Pollen web",
             "<form action=\"/go\"><p>Address<br><input type=\"text\" name=\"u\" size=\"24\"> "
             "<input type=\"submit\" value=\"Go\"></p></form>"
             "<form action=\"/go\"><p>Search<br><input type=\"text\" name=\"q\" size=\"24\"> "
             "<input type=\"submit\" value=\"Search\"></p></form>");
}

// The raw (still encoded) value of key in an urlencoded query, or NULL.
static const char *qget(const char *q, const char *key, size_t *len)
{
    size_t kl = strlen(key);
    while (q && *q) {
        size_t n = strcspn(q, "&");
        if (n > kl && q[kl] == '=' && !strncmp(q, key, kl)) {
            *len = n - kl - 1;
            return q + kl + 1;
        }
        if (n == kl && !strncmp(q, key, kl)) {
            *len = 0;
            return q + n;
        }
        q += n;
        if (*q == '&') {
            q++;
        }
    }
    return NULL;
}

// A /go request with its query (and POST data): a part, a search, a form
// sent from a page, a URL, or the page with the boxes.
static void go(wctx *w, const char *q, bool post, const char *body, size_t blen)
{
    if (!proxy_on) {
        landing(w);
        return;
    }
    size_t pl, nl, ul, el, sl, fl;
    // _u first: a page's form may have fields named p or q.
    const char *fv = qget(q, "_u", &fl);
    const char *pv = fv ? NULL : qget(q, "p", &pl);
    if (pv) {
        const char *nv = qget(q, "n", &nl);
        page *p = page_get((uint32_t)strtoul(pv, NULL, 10));
        if (!p) {
            pda_page(w, 404, "Page gone", "<p>Pollen no longer has this page. Load it again.</p>");
            return;
        }
        send_part(w, p, nv ? atoi(nv) : 1, 200);
        page_put(p);
        return;
    }
    const char *ev = qget(q, "e", &el);
    bool utf8 = ev && el == 1 && *ev == 'u';
    const char *sv = fv ? NULL : qget(q, "q", &sl);
    if (sv && !fv) {
        // A search: the words as UTF-8.
        char words[512];
        if (sl >= sizeof(words) || !sl) {
            landing(w);
            return;
        }
        memcpy(words, sv, sl);
        words[sl] = 0;
        size_t k = strlen(SEARCH);
        memcpy(w->url, SEARCH, k);
        if (!httpx_form_to_utf8(words, sl, w->url + k, sizeof(w->url) - k)) {
            landing(w);
            return;
        }
        fetch(w, false, NULL, 0);
        return;
    }
    if (fv) {
        // A GET form from a page: the target in _u, the fields after it.
        if (!web_url_decode(fv, fl, w->url, sizeof(w->url))) {
            pda_page(w, 400, "Bad address", "<p>That address doesn't work.</p>");
            return;
        }
        size_t eul;
        const char *e2 = qget(q, "_e", &eul);
        bool u8 = e2 && eul == 1 && *e2 == 'u';
        size_t at = strlen(w->url);
        bool first = true;
        for (const char *s = q; *s;) {
            size_t n = strcspn(s, "&");
            bool ours = (n >= 3 && !strncmp(s, "_u=", 3)) || (n >= 3 && !strncmp(s, "_e=", 3));
            if (!ours && n) {
                if (at + 2 >= sizeof(w->url)) {
                    break;
                }
                w->url[at++] = first ? '?' : '&';
                first = false;
                if (u8) {
                    if (!httpx_form_to_utf8(s, n, w->url + at, sizeof(w->url) - at)) {
                        break;
                    }
                    at += strlen(w->url + at);
                } else if (at + n < sizeof(w->url)) {
                    memcpy(w->url + at, s, n);
                    at += n;
                }
                w->url[at] = 0;
            }
            s += n;
            if (*s == '&') {
                s++;
            }
        }
        fetch(w, false, NULL, 0);
        return;
    }
    const char *uv = qget(q, "u", &ul);
    if (!uv || !ul) {
        landing(w);
        return;
    }
    char typed[URLX_MAX];
    if (!web_url_decode(uv, ul, typed, sizeof(typed)) || !urlx_from_user(typed, w->url, sizeof(w->url))) {
        pda_page(w, 400, "Bad address", "<p>That address doesn't work.</p>");
        return;
    }
    if (post && utf8 && blen) {
        // Into w->tmp, then back: the form's text was typed as Windows-1252.
        if (httpx_form_to_utf8(body, blen, w->tmp, sizeof(w->tmp))) {
            blen = strlen(w->tmp);
            if (blen <= BODY_MAX) {
                memcpy(w->body, w->tmp, blen);
                body = w->body;
            }
        }
    }
    fetch(w, post, body, blen);
}

static bool is_own_host(const char *host)
{
    pppserver_state ps;
    pppserver_status(&ps);
    char ip[16];
    const uint8_t *b = (const uint8_t *)&ps.server_ip;
    snprintf(ip, sizeof(ip), "%u.%u.%u.%u", b[0], b[1], b[2], b[3]);
    return !strcmp(host, ip) || !strcmp(host, PPP_SERVER_IP) || !strcmp(host, PPP_ALT_SERVER_IP);
}

// A browser using us as its proxy.
static void proxy_request(wctx *w)
{
    struct timeval tv = {.tv_sec = 10};
    setsockopt(w->pda, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
    int64_t end = now_ms() + PDA_REQ_MS;
    size_t len = 0, hl = 0;
    while (!hl) {
        if (len >= REQ_MAX) {
            pda_page(w, 400, "Bad request", "<p>The request was too long.</p>");
            return;
        }
        int n = pda_recv(w, w->req + len, REQ_MAX - len, end);
        if (n <= 0) {
            return;
        }
        len += (size_t)n;
        w->req[len] = 0;
        hl = httpx_head_len(w->req, len);
    }
    char method[12];
    const char *target;
    size_t tl;
    if (!httpx_request_line(w->req, hl, method, sizeof(method), &target, &tl) || tl >= URLX_MAX) {
        pda_page(w, 400, "Bad request", "<p>Pollen couldn't read the request.</p>");
        return;
    }
    bool post = !strcmp(method, "POST");
    if (!post && strcmp(method, "GET")) {
        pda_page(w, 501, "Not supported",
                 !strcmp(method, "CONNECT") ? "<p>Use http:// addresses; Pollen does the HTTPS.</p>"
                                            : "<p>Pollen's proxy only does GET and POST.</p>");
        return;
    }
    char tgt[URLX_MAX];
    memcpy(tgt, target, tl);
    tgt[tl] = 0;
    long long clen = 0;
    w->cookie[0] = w->cookie_plain[0] = w->auth[0] = 0;
    size_t pos = 0, nl, vl;
    const char *name, *val;
    while (httpx_next_header(w->req, hl, &pos, &name, &nl, &val, &vl)) {
        if (httpx_is(name, nl, "cookie") && vl < COOKIE_MAX) {
            memcpy(w->cookie, val, vl);
            w->cookie[vl] = 0;
            memcpy(w->cookie_plain, val, vl + 1);
        } else if (httpx_is(name, nl, "authorization") && vl < sizeof(w->auth)) {
            memcpy(w->auth, val, vl);
            w->auth[vl] = 0;
        } else if (httpx_is(name, nl, "content-length")) {
            clen = strtoll(val, NULL, 10);
        }
    }
    w->body_len = 0;
    if (post) {
        if (clen < 0 || clen > BODY_MAX) {
            pda_page(w, 413, "Too large", "<p>That form is too large for Pollen.</p>");
            return;
        }
        size_t have = len - hl;
        if (have > (size_t)clen) {
            have = (size_t)clen;
        }
        memcpy(w->body, w->req + hl, have);
        while (have < (size_t)clen) {
            int n = pda_recv(w, w->body + have, (size_t)clen - have, end);
            if (n <= 0) {
                return;
            }
            have += (size_t)n;
        }
        w->body_len = have;
    }
    // A request for Pollen's own address, or sent to us as a server.
    urlx_parts up;
    urlx_split(tgt, &up);
    char host[URLX_HOST_MAX + 1] = "";
    if (up.host_len && up.host_len <= URLX_HOST_MAX) {
        memcpy(host, tgt + up.host_off, up.host_len);
        host[up.host_len] = 0;
    }
    if (tgt[0] == '/' || is_own_host(host)) {
        w->mode = URLX_GO;
        const char *path = tgt + up.path_off;
        if (up.path_len == 3 && !strncmp(path, "/go", 3)) {
            go(w, up.query_len ? tgt + up.query_off + 1 : "", post, w->body, w->body_len);
        } else if (up.path_len <= 1) {
            landing(w);
        } else {
            pda_page(w, 404, "Pollen", "<p>Open Pollen's own pages without the proxy.</p>");
        }
        return;
    }
    if (!proxy_on) {
        landing(w);
        return;
    }
    if (strncmp(tgt, "http://", 7) || !urlx_resolve(tgt, "", w->url, sizeof(w->url))) {
        pda_page(w, 400, "Bad address", "<p>The proxy takes http:// addresses.</p>");
        return;
    }
    // An https address on its own port, marked by urlx_rewrite.
    if (urlx_unmark(w->url, w->next, sizeof(w->next))) {
        memcpy(w->url, w->next, sizeof(w->url));
    }
    w->raw = httpx_request_raw(w->req, hl, w->ae, sizeof(w->ae));
    fetch(w, post, w->body, w->body_len);
}

static void worker_task(void *arg)
{
    wctx *w = arg;
    for (;;) {
        job j;
        // Worker 0 wakes now and then to save the Wikipedia history.
        if (xQueueReceive(jobs, &j, w->index == 0 ? pdMS_TO_TICKS(WIKI_CHECK_MS) : portMAX_DELAY) != pdTRUE) {
            wiki_save_if_due(w);
            continue;
        }
        w->ok = true;
        w->setc_len = 0;
        w->setc[0] = 0;
        w->cookie[0] = 0;
        w->cookie_plain[0] = 0;
        w->auth[0] = 0;
        w->host[0] = 0;
        w->raw = false;
        if (j.kind == JOB_PROXY) {
            w->pda = j.fd;
            w->mode = URLX_PROXY;
            proxy_request(w);
            shutdown(w->pda, SHUT_WR);
            close(w->pda);
        } else {
            w->pda = httpd_req_to_sockfd(j.req);
            w->mode = URLX_GO;
            httpd_handle_t hd = j.req->handle;
            go(w, j.query ? j.query : "", j.body != NULL, j.body, j.body_len);
            httpd_req_async_handler_complete(j.req);
            // The reply had no keep-alive, so the socket goes.
            httpd_sess_trigger_close(hd, w->pda);
            heap_caps_free(j.query);
            heap_caps_free(j.body);
            atomic_fetch_sub(&go_jobs, 1);
        }
        wiki_save_if_due(w);
        // Big pages leave a big buffer; the next fetch starts small.
        if (w->out_cap > 64 * 1024) {
            heap_caps_free(w->out);
            w->out = NULL;
            w->out_cap = 0;
        }
    }
}

static void busy_close(int s)
{
    static const char msg[] = "HTTP/1.0 503 Service Unavailable\r\nContent-Type: text/html\r\nConnection: close\r\n\r\n"
                              "<html><body><p>Pollen is busy, try again.</p></body></html>";
    struct timeval tv = {.tv_sec = 1};
    setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
    send(s, msg, sizeof(msg) - 1, 0);
    close(s);
}

static void listen_task(void *arg)
{
    (void)arg;
    int ls = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    struct ifreq ifr = {0};
    pppserver_netif_name(ifr.ifr_name, sizeof(ifr.ifr_name));
    int one = 1;
    struct sockaddr_in addr = {.sin_family = AF_INET, .sin_port = htons(WEBPROXY_PORT),
                               .sin_addr.s_addr = htonl(INADDR_ANY)};
    // Bound to the PPP netif, so it can't be a proxy for the Wi-Fi side.
    if (ls < 0 || setsockopt(ls, SOL_SOCKET, SO_BINDTODEVICE, &ifr, sizeof(ifr)) != 0 ||
        setsockopt(ls, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one)) != 0 ||
        bind(ls, (struct sockaddr *)&addr, sizeof(addr)) != 0 || listen(ls, 2) != 0) {
        ESP_LOGE(TAG, "can't listen on %s port %d (errno %d)", ifr.ifr_name, WEBPROXY_PORT, errno);
        if (ls >= 0) {
            close(ls);
        }
        vTaskSuspend(NULL);
    }
    ESP_LOGI(TAG, "listening on %s port %d, proxy %s", ifr.ifr_name, WEBPROXY_PORT, proxy_on ? "on" : "off");
    for (;;) {
        int s = accept(ls, NULL, NULL);
        if (s < 0) {
            vTaskDelay(pdMS_TO_TICKS(100));
            continue;
        }
        job j = {.kind = JOB_PROXY, .fd = s};
        if (xQueueSend(jobs, &j, 0) != pdTRUE) {
            busy_close(s);
        }
    }
}

esp_err_t webproxy_go(httpd_req_t *req)
{
    httpd_resp_set_type(req, "text/html; charset=windows-1252");
    if (!jobs) {
        httpd_resp_set_status(req, "503 Service Unavailable");
        return httpd_resp_sendstr(req, "<html><body><p>The web proxy didn't start.</p></body></html>");
    }
    job j = {.kind = JOB_GO, .fd = -1};
    size_t ql = httpd_req_get_url_query_len(req);
    if (ql) {
        j.query = heap_caps_malloc(ql + 1, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (!j.query || httpd_req_get_url_query_str(req, j.query, ql + 1) != ESP_OK) {
            heap_caps_free(j.query);
            return httpd_resp_send_500(req);
        }
    }
    if (req->method == HTTP_POST) {
        if (req->content_len > BODY_MAX) {
            heap_caps_free(j.query);
            httpd_resp_set_status(req, "413 Too Large");
            return httpd_resp_sendstr(req, "<html><body><p>That form is too large for Pollen.</p></body></html>");
        }
        j.body = heap_caps_malloc(req->content_len + 1, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        size_t got = 0;
        int timeouts = 0;
        int64_t end = now_ms() + PDA_REQ_MS;
        while (j.body && got < req->content_len) {
            int n = httpd_req_recv(req, j.body + got, req->content_len - got);
            if (n == HTTPD_SOCK_ERR_TIMEOUT && ++timeouts < 3 && now_ms() < end) {
                continue;
            }
            if (n <= 0) {
                break;
            }
            got += (size_t)n;
        }
        if (!j.body || got < req->content_len) {
            heap_caps_free(j.query);
            heap_caps_free(j.body);
            return ESP_FAIL;
        }
        j.body[got] = 0;
        j.body_len = got;
    }
    // Each queued /go holds an httpd socket; a few stay free for the rest.
    if (atomic_fetch_add(&go_jobs, 1) >= GO_MAX) {
        atomic_fetch_sub(&go_jobs, 1);
        heap_caps_free(j.query);
        heap_caps_free(j.body);
        httpd_resp_set_status(req, "503 Service Unavailable");
        return httpd_resp_sendstr(req, "<html><body><p>Pollen is busy, try again.</p></body></html>");
    }
    httpd_req_t *copy;
    if (httpd_req_async_handler_begin(req, &copy) != ESP_OK) {
        atomic_fetch_sub(&go_jobs, 1);
        heap_caps_free(j.query);
        heap_caps_free(j.body);
        return httpd_resp_send_500(req);
    }
    j.req = copy;
    if (xQueueSend(jobs, &j, 0) != pdTRUE) {
        atomic_fetch_sub(&go_jobs, 1);
        httpd_req_async_handler_complete(copy);
        heap_caps_free(j.query);
        heap_caps_free(j.body);
        httpd_resp_set_status(req, "503 Service Unavailable");
        return httpd_resp_sendstr(req, "<html><body><p>Pollen is busy, try again.</p></body></html>");
    }
    return ESP_OK;
}

void webproxy_status(webproxy_state *st)
{
    memset(st, 0, sizeof(*st));
    st->on = proxy_on;
    st->busy = atomic_load(&busy);
    st->fetches = atomic_load(&fetches);
    st->errors = atomic_load(&errors);
    st->kb_in = atomic_load(&bytes_in) / 1024;
    st->kb_out = atomic_load(&bytes_out) / 1024;
    st->pictures = atomic_load(&pictures_done);
    st->blanks = atomic_load(&blanks);
    portENTER_CRITICAL(&lock);
    st->http_only = http_only_n;
    memcpy(st->last_error, last_error, sizeof(st->last_error));
    portEXIT_CRITICAL(&lock);
    st->stack_free = -1;
    for (int i = 0; i < WORKERS; i++) {
        if (workers[i]) {
            int f = (int)uxTaskGetStackHighWaterMark(workers[i]);   // bytes on ESP-IDF
            if (st->stack_free < 0 || f < st->stack_free) {
                st->stack_free = f;
            }
        }
    }
    if (cache_lock) {
        size_t bytes = 0;
        xSemaphoreTake(cache_lock, portMAX_DELAY);
        for (int i = 0; i < CACHE_PAGES; i++) {
            if (cache[i]) {
                st->cached++;
                bytes += cache[i]->offs[cache[i]->nparts];
            }
        }
        xSemaphoreGive(cache_lock);
        st->cache_kb = (uint32_t)(bytes / 1024);
    }
}

bool webproxy_init(void)
{
    nvs_handle_t h;
    uint8_t v = 0;
    if (nvs_open(NVS_NS, NVS_READONLY, &h) == ESP_OK) {
        if (nvs_get_u8(h, "proxy", &v) != ESP_OK) {
            v = 0;
        }
        nvs_close(h);
    }
    proxy_on = v != 0;
    if (nvs_open(NVS_NS, NVS_READONLY, &h) == ESP_OK) {
        if (nvs_get_u8(h, "proxy_pics", &v) == ESP_OK && v <= WEBPROXY_PICTURES_COLOUR) {
            pictures = v;
        }
        if (nvs_get_u8(h, "proxy_picw", &v) == ESP_OK) {
            pic_width = v ? 320 : 160;
        }
        if (nvs_get_u8(h, "proxy_page", &v) == ESP_OK && v <= 2) {
            page_kb = v == 0 ? 16 : v == 1 ? 30 : 60;
        }
        if (nvs_get_u8(h, "proxy_wiki", &v) == ESP_OK) {
            wiki_on = v != 0;
        }
        nvs_close(h);
    }
    if (!wiki_init()) {
        ESP_LOGE(TAG, "no memory for Wikipedia mode");
    }
    next_id = esp_random() % 100000;
    cache_lock = xSemaphoreCreateMutex();
    pic_lock = xSemaphoreCreateMutex();
    QueueHandle_t q = xQueueCreate(QUEUE_LEN, sizeof(job));
    if (!cache_lock || !pic_lock || !q) {
        return false;
    }
    // Internal RAM: the stack of the task that does the workers' NVS and
    // file writes.
    flash_q = xQueueCreate(WORKERS, sizeof(flash_job));
    if (!flash_q || xTaskCreatePinnedToCore(flash_task, "proxy flash", FLASH_STACK, NULL, 2, NULL, 0) != pdPASS) {
        return false;
    }
    // Set before any worker or the listener runs, they block on it at once.
    jobs = q;
    for (int i = 0; i < WORKERS; i++) {
        wctx *w = heap_caps_calloc(1, sizeof(wctx), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (!w || !(w->flash_done = xSemaphoreCreateBinary())) {
            return false;
        }
        w->index = i;
        w->pda = -1;
        w->r.c.fd = -1;
        // Core 0, away from the irda task; under the bbs task like tls.
        if (xTaskCreatePinnedToCoreWithCaps(worker_task, "proxy", WORKER_STACK, w, 3, &workers[i], 0,
                                            MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) {
            return false;
        }
    }
    return xTaskCreatePinnedToCoreWithCaps(listen_task, "proxy listen", LISTEN_STACK, NULL, 3, NULL, 0,
                                           MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) == pdPASS;
}
