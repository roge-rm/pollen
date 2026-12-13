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
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "htmlfilter.h"
#include "httpx.h"
#include "lwip/sockets.h"
#include "nvs.h"
#include "pagesplit.h"
#include "picture.h"
#include "pppserver.h"
#include "tls.h"
#include "urlx.h"
#include "webform.h"
#include "wifi.h"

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
// Milliseconds.
#define TRY_TLS_MS 5000         // port 443 for an http:// address
#define CONNECT_MS 15000
#define HANDSHAKE_MS 15000
#define READ_MS 20000
#define PDA_REQ_MS 20000        // the PDA's whole request, head and body
#define FETCH_MS 90000          // a whole fetch from the site, redirects too
#define PDA_SEND_MS 60000       // a 30 KB part over IR takes about 6 s

// An honest name: sites like Wikimedia block programs that claim to be a browser.
static const char UA[] = "Pollen/1.0 (web proxy for old browsers)";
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
    char type[64], charset[24];
    char location[URLX_MAX];
    char disp[160];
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
    ps_iter it;
    ps_part part;
    reply r;
    // Where the PDA is: a socket of ours, or httpd's under an async request.
    int pda;
    urlx_mode mode;
    bool ok;                // the PDA's side still takes data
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
static SemaphoreHandle_t pic_lock;          // one picture conversion at a time
static TaskHandle_t workers[WORKERS];
static char last_error[96];                 // under lock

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
static page *build_page(wctx *w, int cut_kb)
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
        at += ps_page(p->blob + at, room, hf_title(&w->filt), w->out ? w->out : "", &w->part, n, total, base,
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
    r->type[0] = r->charset[0] = r->location[0] = r->disp[0] = 0;
    httpx_chunk_init(&r->ch);
    r->got = 0;
    r->eof = false;
    size_t pos = 0, nl, vl;
    const char *name, *val;
    while (httpx_next_header(w->head, hl, &pos, &name, &nl, &val, &vl)) {
        if (httpx_is(name, nl, "content-type")) {
            httpx_ctype(val, vl, r->type, sizeof(r->type), r->charset, sizeof(r->charset));
        } else if (httpx_is(name, nl, "content-length")) {
            r->clen = strtoll(val, NULL, 10);
        } else if (httpx_is(name, nl, "transfer-encoding")) {
            r->chunked = vl >= 7 && !strncasecmp(val + vl - 7, "chunked", 7);
        } else if (httpx_is(name, nl, "location")) {
            size_t k = vl < sizeof(r->location) - 1 ? vl : sizeof(r->location) - 1;
            memcpy(r->location, val, k);
            r->location[k] = 0;
        } else if (httpx_is(name, nl, "content-disposition")) {
            httpx_header_safe(val, vl, r->disp, sizeof(r->disp));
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
    int n = snprintf(w->tmp, sizeof(w->tmp), "%s %s%.*s HTTP/1.1\r\nHost: %s", post ? "POST" : "GET",
                     target[0] == '/' ? "" : "/", (int)tl, target, w->host);
    if (given) {
        n += snprintf(w->tmp + n, sizeof(w->tmp) - (size_t)n, ":%u", port);
    }
    n += snprintf(w->tmp + n, sizeof(w->tmp) - (size_t)n,
                  "\r\nUser-Agent: %s\r\nAccept: text/html,application/xhtml+xml,*/*;q=0.8\r\n"
                  "Accept-Language: en-CA,en;q=0.8\r\nAccept-Encoding: identity\r\nConnection: close\r\n", UA);
    if (post) {
        n += snprintf(w->tmp + n, sizeof(w->tmp) - (size_t)n,
                      "Content-Type: application/x-www-form-urlencoded\r\nContent-Length: %u\r\n", (unsigned)blen);
    }
    if (n >= (int)sizeof(w->tmp) - 2) {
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
    page *p = build_page(w, cut_kb);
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
    int n;
    while ((n = body_read(r, w->head, w->io, sizeof(w->io))) > 0) {
        // Time spent waiting on the PDA doesn't count against the site.
        int64_t t = now_ms();
        if (!pda_send(w, w->io, (size_t)n)) {
            return;
        }
        r->end += now_ms() - t;
    }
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

// Fetches w->url and answers the PDA with it.
static void fetch(wctx *w, bool post, const char *body, size_t blen)
{
    atomic_fetch_add(&fetches, 1);
    atomic_fetch_add(&busy, 1);
    reply *r = &w->r;
    r->end = now_ms() + FETCH_MS;
    fail why = {TLS_ERR_CONNECT, ""};
    for (int hop = 0;; hop++) {
        if (pda_gone(w)) {
            break;
        }
        bool tls = false;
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
        if (is_redirect(r->status) && *r->location) {
            conn_close(&r->c);
            if (!urlx_resolve(w->url, r->location, w->next, sizeof(w->next))) {
                error_page(w, w->host, TLS_ERR_BADREQ, "redirect to a bad address");
                break;
            }
            bool web = !strncmp(w->next, "http://", 7) || !strncmp(w->next, "https://", 8);
            // In proxy mode another host goes back to the browser, so its
            // address and cookies follow; so does anything not http(s).
            if (!web || (w->mode == URLX_PROXY && !urlx_same_host(w->next, w->url))) {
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
    fetch(w, post, w->body, w->body_len);
}

static void worker_task(void *arg)
{
    wctx *w = arg;
    for (;;) {
        job j;
        xQueueReceive(jobs, &j, portMAX_DELAY);
        w->ok = true;
        w->setc_len = 0;
        w->setc[0] = 0;
        w->cookie[0] = 0;
        w->cookie_plain[0] = 0;
        w->auth[0] = 0;
        w->host[0] = 0;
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
        nvs_close(h);
    }
    next_id = esp_random() % 100000;
    cache_lock = xSemaphoreCreateMutex();
    pic_lock = xSemaphoreCreateMutex();
    QueueHandle_t q = xQueueCreate(QUEUE_LEN, sizeof(job));
    if (!cache_lock || !pic_lock || !q) {
        return false;
    }
    // Set before any worker or the listener runs, they block on it at once.
    jobs = q;
    for (int i = 0; i < WORKERS; i++) {
        wctx *w = heap_caps_calloc(1, sizeof(wctx), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (!w) {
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
