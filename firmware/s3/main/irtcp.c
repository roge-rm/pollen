// SPDX-License-Identifier: GPL-3.0-or-later
// See irtcp.h. Nothing here logs the IR key or the host's bytes.
#include "irtcp.h"
#include <errno.h>
#include <fcntl.h>
#include <stdatomic.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "lwip/sockets.h"
#include "mbedtls/net_sockets.h"
#include "mbedtls/pk.h"
#include "mbedtls/sha256.h"
#include "mbedtls/ssl.h"
#include "mbedtls/x509_crt.h"
#include "nvs.h"
#include "psa/crypto.h"
#include "hostlink.h"
#include "uistate.h"
#include "wifi.h"

static const char *TAG = "irtcp";

#define NVS_NS "pollen"
#define K_ON "irhwifi"
#define K_KEY "irhkey"
#define K_PK "irhpk"
#define K_CRT "irhcrt"
#define DER_MAX 1024

// The connection task's stack (PSRAM): a TLS 1.2 handshake with ECDHE and
// ECDSA needs about 6 KB. The key task's (internal, it writes NVS): EC key
// generation and signing, and the NVS writes.
#define TCP_STACK 12288
#define KEY_STACK 8192
#define HANDSHAKE_MS 10000
#define KEY_WAIT_MS 10000
#define WRITE_WAIT_MS 5000
// How often the session loop looks for Pollen's replies when nothing comes
// from the host.
#define POLL_MS 10
// Keepalive: a host that has gone quiet without closing is dropped after
// about a minute.
#define KEEP_IDLE 30
#define KEEP_INTVL 10
#define KEEP_CNT 3

static portMUX_TYPE lock = portMUX_INITIALIZER_UNLOCKED;
// Under lock: ready, key, sha. The DER copies are set once, before ready.
static volatile bool on;
static bool ready;
static char key[IRK_KEY_LEN + 1];
static uint8_t sha[32];
static uint8_t *crt_der, *pk_der;
static size_t crt_len, pk_len;
static atomic_uint key_gen;         // each new key ends a session
// The key task: jobs waiting, and whether it runs (under lock).
enum { JOB_SAVE_ON = 1, JOB_MAKE = 2, JOB_NEW_KEY = 4 };
static atomic_uint jobs;
static bool job_running;
static volatile bool making;
// The connection task's.
static TaskHandle_t task;
static irk_limiter limiter;
static volatile bool listening, connected;
static volatile uint32_t peer_addr;
static atomic_uint n_sessions, n_refused, n_failed, n_locked;

static int64_t now_ms(void)
{
    return esp_timer_get_time() / 1000;
}

static int rng(void *p, unsigned char *buf, size_t len)
{
    (void)p;
    esp_fill_random(buf, len);
    return 0;
}

static void rnd(void *buf, size_t n)
{
    esp_fill_random(buf, n);
}

// --- Setting, key and certificate ---

bool irtcp_on(void)
{
    return on;
}

bool irtcp_key(char out[IRK_KEY_LEN + 1])
{
    portENTER_CRITICAL(&lock);
    bool ok = ready;
    memcpy(out, ok ? key : "", ok ? sizeof(key) : 1);
    portEXIT_CRITICAL(&lock);
    return ok;
}

static bool sha_copy(uint8_t out[32])
{
    portENTER_CRITICAL(&lock);
    bool ok = ready;
    memcpy(out, sha, 32);
    portEXIT_CRITICAL(&lock);
    return ok;
}

bool irtcp_fingerprint(char out[IRK_FP_TEXT])
{
    uint8_t h[32];
    if (!sha_copy(h)) {
        out[0] = 0;
        return false;
    }
    irk_fp_text(h, out);
    return true;
}

bool irtcp_fingerprint_lines(char out[4][IRK_FP_LINE])
{
    uint8_t h[32];
    if (!sha_copy(h)) {
        memset(out, 0, 4 * IRK_FP_LINE);
        return false;
    }
    irk_fp_lines(h, out);
    return true;
}

void irtcp_status(irtcp_state *st)
{
    memset(st, 0, sizeof(*st));
    st->on = on;
    portENTER_CRITICAL(&lock);
    st->ready = ready;
    portEXIT_CRITICAL(&lock);
    st->making = making;
    st->listening = listening;
    st->connected = connected;
    st->peer = connected ? peer_addr : 0;
    st->sessions = atomic_load(&n_sessions);
    st->refused = atomic_load(&n_refused);
    st->failed = atomic_load(&n_failed);
    st->locked = atomic_load(&n_locked);
}

static uint8_t *psram_copy(const uint8_t *d, size_t n)
{
    uint8_t *p = heap_caps_malloc(n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (p) {
        memcpy(p, d, n);
    }
    return p;
}

// A new EC P-256 key and a self-signed certificate for it, as DER in PSRAM.
// The certificate's dates don't matter: hosts check its fingerprint.
static bool make_cert(uint8_t **crt, size_t *clen, uint8_t **pk, size_t *plen)
{
    mbedtls_pk_context k;
    mbedtls_x509write_cert w;
    mbedtls_pk_init(&k);
    mbedtls_x509write_crt_init(&w);
    uint8_t *buf = heap_caps_malloc(DER_MAX, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    uint8_t serial[16];
    esp_fill_random(serial, sizeof(serial));
    serial[0] = (serial[0] & 0x7f) | 0x40;      // positive, 16 bytes
    bool ok = false;
    *crt = *pk = NULL;
    int r = buf ? mbedtls_pk_setup(&k, mbedtls_pk_info_from_type(MBEDTLS_PK_ECKEY)) : -1;
    if (r == 0) {
        r = mbedtls_ecp_gen_key(MBEDTLS_ECP_DP_SECP256R1, mbedtls_pk_ec(k), rng, NULL);
    }
    if (r == 0) {
        mbedtls_x509write_crt_set_version(&w, MBEDTLS_X509_CRT_VERSION_3);
        mbedtls_x509write_crt_set_md_alg(&w, MBEDTLS_MD_SHA256);
        mbedtls_x509write_crt_set_subject_key(&w, &k);
        mbedtls_x509write_crt_set_issuer_key(&w, &k);
        r = mbedtls_x509write_crt_set_subject_name(&w, "CN=Pollen IR host");
    }
    if (r == 0) {
        r = mbedtls_x509write_crt_set_issuer_name(&w, "CN=Pollen IR host");
    }
    if (r == 0) {
        r = mbedtls_x509write_crt_set_serial_raw(&w, serial, sizeof(serial));
    }
    if (r == 0) {
        r = mbedtls_x509write_crt_set_validity(&w, "20260101000000", "20991231235959");
    }
    if (r == 0) {
        // Both write at the end of buf.
        int n = mbedtls_x509write_crt_der(&w, buf, DER_MAX, rng, NULL);
        if (n > 0 && (*crt = psram_copy(buf + DER_MAX - n, (size_t)n)) != NULL) {
            *clen = (size_t)n;
            n = mbedtls_pk_write_key_der(&k, buf, DER_MAX);
            if (n > 0 && (*pk = psram_copy(buf + DER_MAX - n, (size_t)n)) != NULL) {
                *plen = (size_t)n;
                ok = true;
            }
        }
        if (!ok) {
            ESP_LOGE(TAG, "certificate not written (%d)", n);
        }
    } else {
        ESP_LOGE(TAG, "key not made (-0x%04x)", (unsigned)-r);
    }
    if (buf) {
        memset(buf, 0, DER_MAX);
        heap_caps_free(buf);
    }
    if (!ok) {
        heap_caps_free(*crt);
        heap_caps_free(*pk);
        *crt = *pk = NULL;
    }
    mbedtls_x509write_crt_free(&w);
    mbedtls_pk_free(&k);
    return ok;
}

static bool save(const char *what, esp_err_t (*fn)(nvs_handle_t h, void *arg), void *arg)
{
    nvs_handle_t h;
    esp_err_t e = nvs_open(NVS_NS, NVS_READWRITE, &h);
    if (e == ESP_OK) {
        e = fn(h, arg);
        if (e == ESP_OK) {
            e = nvs_commit(h);
        }
        nvs_close(h);
    }
    if (e != ESP_OK) {
        ESP_LOGE(TAG, "%s not saved: %s", what, esp_err_to_name(e));
    }
    return e == ESP_OK;
}

static esp_err_t save_on(nvs_handle_t h, void *arg)
{
    return nvs_set_u8(h, K_ON, *(bool *)arg);
}

static esp_err_t save_key(nvs_handle_t h, void *arg)
{
    return nvs_set_str(h, K_KEY, arg);
}

static esp_err_t save_cert(nvs_handle_t h, void *arg)
{
    (void)arg;
    esp_err_t e = nvs_set_blob(h, K_PK, pk_der, pk_len);
    return e == ESP_OK ? nvs_set_blob(h, K_CRT, crt_der, crt_len) : e;
}

// A new IR key, saved, then used.
static bool new_key(void)
{
    char k[IRK_KEY_LEN + 1];
    irk_make_key(k, rnd);
    if (!save("IR key", save_key, k)) {
        memset(k, 0, sizeof(k));
        return false;
    }
    portENTER_CRITICAL(&lock);
    memcpy(key, k, sizeof(key));
    portEXIT_CRITICAL(&lock);
    memset(k, 0, sizeof(k));
    atomic_fetch_add(&key_gen, 1);
    return true;
}

// Makes what's missing. The certificate is made once and kept.
static void make_missing(void)
{
    if (!crt_der) {
        uint8_t *c, *p;
        size_t cl, pl;
        if (!make_cert(&c, &cl, &p, &pl)) {
            return;
        }
        uint8_t h[32];
        mbedtls_sha256(c, cl, h, 0);
        crt_der = c;
        crt_len = cl;
        pk_der = p;
        pk_len = pl;
        if (!save("certificate", save_cert, NULL)) {
            // Used until the next restart, made again then.
        }
        portENTER_CRITICAL(&lock);
        memcpy(sha, h, sizeof(sha));
        portEXIT_CRITICAL(&lock);
        ESP_LOGI(TAG, "certificate made, %u bytes", (unsigned)cl);
    }
    portENTER_CRITICAL(&lock);
    bool have_key = key[0] != 0;
    portEXIT_CRITICAL(&lock);
    if (!have_key && !new_key()) {
        return;
    }
    portENTER_CRITICAL(&lock);
    ready = true;
    portEXIT_CRITICAL(&lock);
}

static void key_task(void *arg)
{
    (void)arg;
    for (;;) {
        unsigned j = atomic_exchange(&jobs, 0);
        if (j & JOB_SAVE_ON) {
            bool v = on;
            save("setting", save_on, &v);
        }
        if (j & JOB_MAKE) {
            make_missing();
        }
        if (j & JOB_NEW_KEY) {
            portENTER_CRITICAL(&lock);
            bool r = ready;
            portEXIT_CRITICAL(&lock);
            if (r && new_key()) {
                ESP_LOGI(TAG, "new IR key");
                uis_event("New IR key");
            }
        }
        if (j && task) {
            xTaskNotifyGive(task);
        }
        bool done = false;
        portENTER_CRITICAL(&lock);
        if (atomic_load(&jobs) == 0) {
            job_running = false;
            making = false;
            done = true;
        }
        portEXIT_CRITICAL(&lock);
        if (done) {
            ESP_LOGI(TAG, "key task done, %u bytes of stack left", (unsigned)uxTaskGetStackHighWaterMark(NULL));
            vTaskDelete(NULL);
        }
    }
}

// Hands jobs to the key task, starting it if it isn't running.
static bool kick(unsigned job)
{
    atomic_fetch_or(&jobs, job);
    bool start = false;
    portENTER_CRITICAL(&lock);
    if (job & (JOB_MAKE | JOB_NEW_KEY)) {
        making = true;
    }
    if (!job_running) {
        job_running = start = true;
    }
    portEXIT_CRITICAL(&lock);
    // Core 0, away from the irda task. Internal stack: it writes NVS.
    if (start && xTaskCreatePinnedToCore(key_task, "irhost key", KEY_STACK, NULL, 2, NULL, 0) != pdPASS) {
        portENTER_CRITICAL(&lock);
        job_running = false;
        portEXIT_CRITICAL(&lock);
        making = false;
        ESP_LOGE(TAG, "no memory for the key task");
        return false;
    }
    return true;
}

bool irtcp_set(bool v)
{
    on = v;
    portENTER_CRITICAL(&lock);
    bool r = ready;
    portEXIT_CRITICAL(&lock);
    ESP_LOGI(TAG, "IR host on Wi-Fi %s", v ? "on" : "off");
    bool ok = kick(JOB_SAVE_ON | (v && !r ? JOB_MAKE : 0));
    if (task) {
        xTaskNotifyGive(task);
    }
    return ok;
}

bool irtcp_key_new(void)
{
    portENTER_CRITICAL(&lock);
    bool r = ready;
    portEXIT_CRITICAL(&lock);
    return r && kick(JOB_NEW_KEY);
}

// From app_main's task (internal stack), so it may read NVS.
static void load(void)
{
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READONLY, &h) != ESP_OK) {
        return;
    }
    uint8_t v = 0;
    if (nvs_get_u8(h, K_ON, &v) == ESP_OK) {
        on = v != 0;
    }
    char k[IRK_KEY_LEN + 1];
    size_t kl = sizeof(k);
    if (nvs_get_str(h, K_KEY, k, &kl) == ESP_OK && irk_key_valid(k)) {
        memcpy(key, k, sizeof(key));
    }
    memset(k, 0, sizeof(k));
    uint8_t *buf = heap_caps_malloc(DER_MAX, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    size_t cl = DER_MAX, pl = DER_MAX;
    if (buf && nvs_get_blob(h, K_CRT, buf, &cl) == ESP_OK) {
        crt_der = psram_copy(buf, cl);
        crt_len = cl;
        if (crt_der && nvs_get_blob(h, K_PK, buf, &pl) == ESP_OK) {
            pk_der = psram_copy(buf, pl);
            pk_len = pl;
        }
        if (!pk_der) {
            heap_caps_free(crt_der);
            crt_der = NULL;
        }
    }
    if (buf) {
        memset(buf, 0, DER_MAX);
        heap_caps_free(buf);
    }
    nvs_close(h);
    if (crt_der) {
        mbedtls_sha256(crt_der, crt_len, sha, 0);
    }
    ready = crt_der && key[0];
}

// --- The connection ---

static bool would_block(void)
{
    return errno == EAGAIN || errno == EWOULDBLOCK || errno == EINPROGRESS;
}

static void nonblocking(int s)
{
    fcntl(s, F_SETFL, fcntl(s, F_GETFL, 0) | O_NONBLOCK);
}

static int bio_send(void *ctx, const unsigned char *buf, size_t len)
{
    int r = send(*(int *)ctx, buf, len, 0);
    if (r >= 0) {
        return r;
    }
    if (would_block()) {
        return MBEDTLS_ERR_SSL_WANT_WRITE;
    }
    return errno == ECONNRESET || errno == EPIPE ? MBEDTLS_ERR_NET_CONN_RESET : MBEDTLS_ERR_NET_SEND_FAILED;
}

static int bio_recv(void *ctx, unsigned char *buf, size_t len)
{
    int r = recv(*(int *)ctx, buf, len, 0);
    if (r >= 0) {
        return r;
    }
    if (would_block()) {
        return MBEDTLS_ERR_SSL_WANT_READ;
    }
    return errno == ECONNRESET ? MBEDTLS_ERR_NET_CONN_RESET : MBEDTLS_ERR_NET_RECV_FAILED;
}

// Waits up to ms for a to be readable (or writable with write), or b
// readable if it's not -1.
static void wait_fds(int a, bool write, int b, int ms)
{
    fd_set rs, ws;
    FD_ZERO(&rs);
    FD_ZERO(&ws);
    FD_SET(a, write ? &ws : &rs);
    if (b >= 0) {
        FD_SET(b, &rs);
    }
    struct timeval tv = {.tv_sec = ms / 1000, .tv_usec = (ms % 1000) * 1000};
    select((a > b ? a : b) + 1, &rs, &ws, NULL, &tv);
}

static bool want(int r)
{
    return r == MBEDTLS_ERR_SSL_WANT_READ || r == MBEDTLS_ERR_SSL_WANT_WRITE;
}

static bool write_all(mbedtls_ssl_context *ssl, int fd, const uint8_t *d, size_t n)
{
    int64_t end = now_ms() + WRITE_WAIT_MS;
    while (n) {
        int r = mbedtls_ssl_write(ssl, d, n);
        if (r > 0) {
            d += r;
            n -= (size_t)r;
        } else if (!want(r) || now_ms() > end) {
            return false;
        } else {
            wait_fds(fd, r == MBEDTLS_ERR_SSL_WANT_WRITE, -1, 100);
        }
    }
    return true;
}

// The listener and TLS state, in PSRAM while the listener runs.
typedef struct {
    mbedtls_ssl_config conf;
    mbedtls_x509_crt crt;
    mbedtls_pk_context pk;
    mbedtls_ssl_context ssl;
    irk_gate gate;
    uint8_t rx[2048];
    int fd;
} srv;

static const int suites[] = {
    MBEDTLS_TLS_ECDHE_ECDSA_WITH_AES_128_GCM_SHA256,
    MBEDTLS_TLS_ECDHE_ECDSA_WITH_AES_256_GCM_SHA384,
    0,
};

static void srv_free(srv *s)
{
    mbedtls_ssl_free(&s->ssl);
    mbedtls_ssl_config_free(&s->conf);
    mbedtls_x509_crt_free(&s->crt);
    mbedtls_pk_free(&s->pk);
    memset(s, 0, sizeof(*s));
    heap_caps_free(s);
}

static srv *srv_new(void)
{
    srv *s = heap_caps_calloc(1, sizeof(srv), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!s) {
        return NULL;
    }
    mbedtls_ssl_config_init(&s->conf);
    mbedtls_x509_crt_init(&s->crt);
    mbedtls_pk_init(&s->pk);
    mbedtls_ssl_init(&s->ssl);
    s->fd = -1;
    int r = mbedtls_x509_crt_parse_der(&s->crt, crt_der, crt_len);
    if (r == 0) {
        r = mbedtls_pk_parse_key(&s->pk, pk_der, pk_len, NULL, 0, rng, NULL);
    }
    if (r == 0) {
        r = mbedtls_ssl_config_defaults(&s->conf, MBEDTLS_SSL_IS_SERVER, MBEDTLS_SSL_TRANSPORT_STREAM,
                                        MBEDTLS_SSL_PRESET_DEFAULT);
    }
    if (r == 0) {
        // TLS 1.2 only: this build's TLS 1.3 has PSK key exchanges only.
        mbedtls_ssl_conf_min_tls_version(&s->conf, MBEDTLS_SSL_VERSION_TLS1_2);
        mbedtls_ssl_conf_max_tls_version(&s->conf, MBEDTLS_SSL_VERSION_TLS1_2);
        mbedtls_ssl_conf_ciphersuites(&s->conf, suites);
        mbedtls_ssl_conf_rng(&s->conf, rng, NULL);
        mbedtls_ssl_conf_authmode(&s->conf, MBEDTLS_SSL_VERIFY_NONE);
        r = mbedtls_ssl_conf_own_cert(&s->conf, &s->crt, &s->pk);
    }
    if (r == 0) {
        r = mbedtls_ssl_setup(&s->ssl, &s->conf);
    }
    if (r != 0) {
        ESP_LOGE(TAG, "TLS setup failed (-0x%04x)", (unsigned)-r);
        srv_free(s);
        return NULL;
    }
    mbedtls_ssl_set_bio(&s->ssl, &s->fd, bio_send, bio_recv, NULL);
    return s;
}

static int listen_open(void)
{
    esp_netif_t *n = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
    struct ifreq ifr = {0};
    if (!n || esp_netif_get_netif_impl_name(n, ifr.ifr_name) != ESP_OK) {
        return -1;
    }
    int ls = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    int one = 1;
    struct sockaddr_in addr = {.sin_family = AF_INET, .sin_port = htons(IRTCP_PORT),
                               .sin_addr.s_addr = htonl(INADDR_ANY)};
    // Bound to the Wi-Fi station, so nothing from the PDA's PPP link reaches it.
    if (ls < 0 || setsockopt(ls, SOL_SOCKET, SO_BINDTODEVICE, &ifr, sizeof(ifr)) != 0 ||
        setsockopt(ls, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one)) != 0 ||
        bind(ls, (struct sockaddr *)&addr, sizeof(addr)) != 0 || listen(ls, 1) != 0) {
        ESP_LOGE(TAG, "can't listen on %s port %d (errno %d)", ifr.ifr_name, IRTCP_PORT, errno);
        if (ls >= 0) {
            close(ls);
        }
        return -1;
    }
    nonblocking(ls);
    ESP_LOGI(TAG, "listening on %s port %d, %u bytes internal heap free", ifr.ifr_name, IRTCP_PORT,
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
    return ls;
}

static bool still_on(unsigned kg)
{
    return on && wifi_connected() && atomic_load(&key_gen) == kg;
}

// Closes a connection with TLS's close_notify, if it got that far.
static void conn_close(srv *s, bool tls)
{
    if (tls) {
        mbedtls_ssl_close_notify(&s->ssl);
    }
    close(s->fd);
    s->fd = -1;
    mbedtls_ssl_session_reset(&s->ssl);
}

// After KEY_OK: the host's bytes to the session and Pollen's back, until
// either side closes, the host stops reading, the setting goes off, Wi-Fi
// drops or the key changes. A second connection meanwhile is closed at once.
static const char *session(srv *s, int ls, unsigned kg)
{
    bool wr_wait = false;
    // Length of a write mbedtls answered WANT_READ or WANT_WRITE to: it has to be retried
    // with the same length, even if more bytes have been queued since.
    size_t pending = 0;
    for (;;) {
        if (!still_on(kg)) {
            return !on ? "turned off" : !wifi_connected() ? "Wi-Fi down" : "new IR key";
        }
        if (hostlink_tcp_stalled()) {
            return "the host stopped reading";
        }
        const uint8_t *p;
        size_t k;
        wr_wait = false;
        while ((k = hostlink_tcp_peek(&p)) != 0) {
            if (pending) {
                k = pending; // the queue only grows at its tail, so p still starts the same bytes
            }
            int r = mbedtls_ssl_write(&s->ssl, p, k);
            if (r > 0) {
                pending = 0;
                hostlink_tcp_consume((size_t)r);
            } else if (want(r)) {
                wr_wait = r == MBEDTLS_ERR_SSL_WANT_WRITE;
                pending = k;
                break;
            } else {
                return "write failed";
            }
        }
        bool more = false;
        size_t room = hostlink_tcp_room();
        if (room) {
            int r = mbedtls_ssl_read(&s->ssl, s->rx, room < sizeof(s->rx) ? room : sizeof(s->rx));
            if (r > 0) {
                hostlink_tcp_put(s->rx, (size_t)r);
                more = true;
            } else if (r == 0 || r == MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY) {
                return "closed by the host";
            } else if (!want(r)) {
                return "read failed";
            }
        }
        struct sockaddr_in peer;
        socklen_t len = sizeof(peer);
        int extra = accept(ls, (struct sockaddr *)&peer, &len);
        if (extra >= 0) {
            close(extra);
            atomic_fetch_add(&n_refused, 1);
            ESP_LOGW(TAG, "second connection closed, a session is up");
        }
        if (more || (room && mbedtls_ssl_get_bytes_avail(&s->ssl))) {
            continue;
        }
        wait_fds(s->fd, wr_wait, ls, POLL_MS);
    }
}

// One connection from accept to close.
static void serve(srv *s, int ls, int fd, uint32_t addr)
{
    char ip[16];
    inet_ntoa_r(*(struct in_addr *)&addr, ip, sizeof(ip));
    uint64_t now = (uint64_t)esp_timer_get_time();
    if (!irk_limit_allowed(&limiter, addr, now)) {
        close(fd);
        atomic_fetch_add(&n_locked, 1);
        ESP_LOGW(TAG, "%s locked out after wrong keys", ip);
        return;
    }
    int one = 1, idle = KEEP_IDLE, intvl = KEEP_INTVL, cnt = KEEP_CNT;
    setsockopt(fd, SOL_SOCKET, SO_KEEPALIVE, &one, sizeof(one));
    setsockopt(fd, IPPROTO_TCP, TCP_KEEPIDLE, &idle, sizeof(idle));
    setsockopt(fd, IPPROTO_TCP, TCP_KEEPINTVL, &intvl, sizeof(intvl));
    setsockopt(fd, IPPROTO_TCP, TCP_KEEPCNT, &cnt, sizeof(cnt));
    setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
    nonblocking(fd);
    s->fd = fd;
    unsigned kg = atomic_load(&key_gen);

    int64_t end = now_ms() + HANDSHAKE_MS;
    int r;
    while ((r = mbedtls_ssl_handshake(&s->ssl)) != 0) {
        if (!want(r) || now_ms() > end || !still_on(kg)) {
            ESP_LOGW(TAG, "%s: TLS handshake failed (-0x%04x)", ip, (unsigned)-r);
            irk_limit_fail(&limiter, addr, (uint64_t)esp_timer_get_time());
            atomic_fetch_add(&n_failed, 1);
            conn_close(s, false);
            return;
        }
        wait_fds(fd, r == MBEDTLS_ERR_SSL_WANT_WRITE, -1, 100);
    }

    // KEY first.
    char k[IRK_KEY_LEN + 1];
    irtcp_key(k);
    irk_gate_init(&s->gate);
    end = now_ms() + KEY_WAIT_MS;
    size_t used = 0, got = 0;
    uint8_t reply[32];
    size_t rn = 0;
    while (s->gate.result == IRK_GATE_MORE) {
        r = mbedtls_ssl_read(&s->ssl, s->rx, sizeof(s->rx));
        if (r > 0) {
            got = (size_t)r;
            irk_gate_feed(&s->gate, k, s->rx, got, &used);
        } else if (want(r) && now_ms() < end && still_on(kg)) {
            wait_fds(fd, false, -1, 100);
        } else {
            if (want(r) && now_ms() >= end) {
                rn = irk_gate_timeout_reply(reply, sizeof(reply));
            }
            break;
        }
    }
    memset(k, 0, sizeof(k));
    if (s->gate.result != IRK_GATE_OK) {
        if (s->gate.result != IRK_GATE_MORE) {
            rn = irk_gate_reply(&s->gate, reply, sizeof(reply));
        }
        if (rn) {
            write_all(&s->ssl, fd, reply, rn);
        }
        bool locked = irk_limit_fail(&limiter, addr, (uint64_t)esp_timer_get_time());
        atomic_fetch_add(&n_failed, 1);
        ESP_LOGW(TAG, "%s: %s%s", ip,
                 s->gate.result == IRK_GATE_WRONG ? "wrong key" : "no KEY first",
                 locked ? ", locked out for a minute" : "");
        if (s->gate.result == IRK_GATE_WRONG) {
            uis_event("Wrong IR key from %s", ip);
        }
        conn_close(s, true);
        return;
    }
    irk_limit_ok(&limiter, addr);
    rn = irk_gate_reply(&s->gate, reply, sizeof(reply));
    if (!write_all(&s->ssl, fd, reply, rn)) {
        conn_close(s, true);
        return;
    }
    hostlink_tcp_begin();
    peer_addr = addr;
    connected = true;
    atomic_fetch_add(&n_sessions, 1);
    ESP_LOGI(TAG, "%s: session started", ip);
    uis_event("IR host %s", ip);
    // What came after the KEY, once the irhost task has dropped the last
    // session's leftovers.
    const char *why = NULL;
    if (got > used) {
        int64_t until = now_ms() + 500;
        while (!hostlink_tcp_put(s->rx + used, got - used)) {
            if (now_ms() > until) {
                why = "no room for the first bytes";
                break;
            }
            vTaskDelay(1);
        }
    }
    if (!why) {
        why = session(s, ls, kg);
    }
    hostlink_tcp_end();
    connected = false;
    ESP_LOGI(TAG, "%s: session ended, %s", ip, why);
    conn_close(s, true);
}

static void tcp_task(void *arg)
{
    (void)arg;
    int ls = -1;
    srv *s = NULL;
    for (;;) {
        bool up;
        portENTER_CRITICAL(&lock);
        up = ready;
        portEXIT_CRITICAL(&lock);
        up = up && on && wifi_connected();
        if (!up) {
            if (ls >= 0) {
                close(ls);
                ls = -1;
                srv_free(s);
                s = NULL;
                listening = false;
                ESP_LOGI(TAG, "stopped listening");
            }
            ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(1000));
            continue;
        }
        if (ls < 0) {
            s = srv_new();
            ls = s ? listen_open() : -1;
            if (ls < 0) {
                if (s) {
                    srv_free(s);
                    s = NULL;
                }
                ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(5000));
                continue;
            }
            listening = true;
        }
        wait_fds(ls, false, -1, 500);
        struct sockaddr_in peer;
        socklen_t len = sizeof(peer);
        int fd = accept(ls, (struct sockaddr *)&peer, &len);
        if (fd >= 0) {
            serve(s, ls, fd, peer.sin_addr.s_addr);
        }
    }
}

bool irtcp_init(void)
{
    load();
    irk_limit_init(&limiter);
    // mbedTLS's PK and TLS code run on PSA crypto; tls.c may not have started it.
    if (psa_crypto_init() != PSA_SUCCESS) {
        return false;
    }
    if (on && !ready && !kick(JOB_MAKE)) {
        return false;
    }
    // Core 0, away from the irda task, under the bbs task.
    return xTaskCreatePinnedToCoreWithCaps(tcp_task, "irtcp", TCP_STACK, NULL, 3, &task, 0,
                                           MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) == pdPASS;
}
