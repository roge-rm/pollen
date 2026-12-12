// SPDX-License-Identifier: GPL-3.0-or-later
// See tls.h. Nothing here logs or keeps payload bytes.
#include "tls.h"
#include <errno.h>
#include <fcntl.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_crt_bundle.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "lwip/api.h"
#include "lwip/netdb.h"
#include "lwip/priv/sockets_priv.h"
#include "lwip/priv/tcpip_priv.h"
#include "lwip/sockets.h"
#include "lwip/tcp.h"
#include "mbedtls/ctr_drbg.h"
#include "mbedtls/entropy.h"
#include "mbedtls/net_sockets.h"
#include "mbedtls/ssl.h"
#include "mbedtls/x509_crt.h"
#include "nvs.h"
#include "pppserver.h"
#include "tlsreq.h"
#include "uistate.h"
#include "wifi.h"

_Static_assert(MBEDTLS_ERR_X509_CERT_VERIFY_FAILED == TLSREQ_MBEDTLS_CERT_VERIFY_FAILED, "mbedTLS value");
_Static_assert(MBEDTLS_X509_BADCERT_EXPIRED == TLSREQ_BADCERT_EXPIRED, "mbedTLS value");
_Static_assert(MBEDTLS_X509_BADCERT_REVOKED == TLSREQ_BADCERT_REVOKED, "mbedTLS value");
_Static_assert(MBEDTLS_X509_BADCERT_CN_MISMATCH == TLSREQ_BADCERT_CN_MISMATCH, "mbedTLS value");
_Static_assert(MBEDTLS_X509_BADCERT_NOT_TRUSTED == TLSREQ_BADCERT_NOT_TRUSTED, "mbedTLS value");
_Static_assert(MBEDTLS_X509_BADCERT_FUTURE == TLSREQ_BADCERT_FUTURE, "mbedTLS value");

static const char *TAG = "tls";

#define NVS_NS "pollen"
// Worker stacks: a handshake with RSA and ECDHE needs about 6 KB.
#define WORKER_STACK 10240
#define LISTEN_STACK 3072
// How long an ERR reply or a closing PDA gets before the socket goes.
#define CLOSE_WAIT_MS 2000
#define BUSY_WAIT_MS 300     // listener waits at most this long on a BUSY close
// Server leg keepalive: first probe after 2 min idle, then every 30 s.
#define KEEP_IDLE 120
#define KEEP_INTVL 30
#define KEEP_CNT 4

static volatile bool offload_on;
static portMUX_TYPE lock = portMUX_INITIALIZER_UNLOCKED;
static uint8_t used;                 // slots, under lock
static atomic_uint total, refused, next_id;

typedef struct {
    TaskHandle_t task;
    int pda;            // set by the listener before it wakes the task
    uint32_t peer;      // the PDA's address, network order
    uint32_t id;
    int index;
} slot;

static slot slots[TLS_SESSIONS_MAX];

// One session's state, in PSRAM.
typedef struct {
    mbedtls_ssl_context ssl;
    mbedtls_ssl_config conf;
    mbedtls_ctr_drbg_context drbg;
    mbedtls_entropy_context entropy;
    int srv;
    char host[TLSREQ_HOST_MAX + 1];
    uint16_t port;
    char req[TLSREQ_LINE_MAX + 1];
    size_t req_len;
    uint8_t up[1024];   // PDA to server
    size_t up_len, up_off;
    uint8_t down[2048]; // server to PDA
    size_t down_len, down_off;
    uint32_t up_bytes, down_bytes;
    int err;            // last mbedTLS or socket error
} session;

static int64_t now_ms(void)
{
    return esp_timer_get_time() / 1000;
}

static bool would_block(void)
{
    return errno == EAGAIN || errno == EWOULDBLOCK;
}

static void nonblocking(int s)
{
    fcntl(s, F_SETFL, fcntl(s, F_GETFL, 0) | O_NONBLOCK);
}

// Waits up to ms for s to be readable (or writable). False on timeout.
static bool wait_fd(int s, bool write, int ms)
{
    fd_set set;
    FD_ZERO(&set);
    FD_SET(s, &set);
    struct timeval tv = {.tv_sec = ms / 1000, .tv_usec = (ms % 1000) * 1000};
    return select(s + 1, write ? NULL : &set, write ? &set : NULL, NULL, &tv) > 0;
}

// Writes all of buf within ms; false if it couldn't.
static bool send_all(int s, const void *buf, size_t n, int ms)
{
    const uint8_t *p = buf;
    int64_t end = now_ms() + ms;
    while (n) {
        int r = send(s, p, n, 0);
        if (r > 0) {
            p += r;
            n -= (size_t)r;
            continue;
        }
        int64_t left = end - now_ms();
        if ((r < 0 && !would_block()) || left <= 0 || !wait_fd(s, true, (int)left)) {
            return false;
        }
    }
    return true;
}

// FIN: no more from us, then what the PDA still sends is read and dropped
// until it closes too, so its last bytes don't turn the close into a RST.
static void close_fin(int s)
{
    shutdown(s, SHUT_WR);
    uint8_t junk[64];
    int64_t end = now_ms() + CLOSE_WAIT_MS;
    for (;;) {
        int r = recv(s, junk, sizeof(junk), 0);
        if (r == 0 || (r < 0 && !would_block())) {
            break;
        }
        int64_t left = end - now_ms();
        if (left <= 0 || (r < 0 && !wait_fd(s, false, (int)left))) {
            break;
        }
    }
    close(s);
}

struct abort_call {
    struct tcpip_api_call_data call;
    int fd;
};

static err_t do_abort(struct tcpip_api_call_data *c)
{
    struct abort_call *a = (struct abort_call *)c;
    struct lwip_sock *sock = lwip_socket_dbg_get_socket(a->fd);
    if (sock && sock->conn && NETCONNTYPE_GROUP(netconn_type(sock->conn)) == NETCONN_TCP &&
        sock->conn->pcb.tcp) {
        tcp_abort(sock->conn->pcb.tcp);
    }
    return ERR_OK;
}

// RST: lwIP's sockets only send one on close with unread data, so the PCB
// is aborted in the tcpip thread first.
static void close_rst(int s)
{
    struct abort_call a = {.fd = s};
    tcpip_api_call(do_abort, &a.call);
    close(s);
}

// --- Setting ---

bool tls_offload_on(void)
{
    return offload_on;
}

bool tls_offload_set(bool on)
{
    offload_on = on;
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) != ESP_OK) {
        return false;
    }
    bool ok = nvs_set_u8(h, "tls", on) == ESP_OK && nvs_commit(h) == ESP_OK;
    nvs_close(h);
    ESP_LOGI(TAG, "offload %s", on ? "on" : "off");
    return ok;
}

void tls_offload_status(tls_state *st)
{
    portENTER_CRITICAL(&lock);
    st->open = tls_slot_count(used);
    portEXIT_CRITICAL(&lock);
    st->total = atomic_load(&total);
    st->refused = atomic_load(&refused);
}

// --- Sessions ---

// ERR reply, a log line and a note on the screen, then FIN.
static void refuse(int pda, uint32_t id, const char *target, tls_err e, const char *text)
{
    char line[160];
    size_t n = tls_err_reply(line, sizeof(line), e, text);
    send_all(pda, line, n, CLOSE_WAIT_MS);
    close_fin(pda);
    atomic_fetch_add(&refused, 1);
    ESP_LOGW(TAG, "#%lu %s ERR %s %s", (unsigned long)id, target, tls_err_name(e), text);
    uis_event("TLS failed: %s", tls_err_note(e));
}

// BUSY from the listener, so it can't hold up accept for long. Unread bytes
// would turn the close into a RST and lose the reply, so they're read first.
static void refuse_busy(int pda, uint32_t id)
{
    uint8_t junk[64];
    while (recv(pda, junk, sizeof(junk), 0) > 0) {
    }
    char line[64];
    size_t n = tls_err_reply(line, sizeof(line), TLS_ERR_BUSY, "all sessions in use");
    send(pda, line, n, 0);
    shutdown(pda, SHUT_WR);
    int64_t end = now_ms() + BUSY_WAIT_MS;
    for (;;) {
        int r = recv(pda, junk, sizeof(junk), 0);
        int64_t left = end - now_ms();
        if (r == 0 || (r < 0 && !would_block()) || left <= 0 || (r < 0 && !wait_fd(pda, false, (int)left))) {
            break;
        }
    }
    close(pda);
    atomic_fetch_add(&refused, 1);
    ESP_LOGW(TAG, "#%lu - ERR BUSY all sessions in use", (unsigned long)id);
    uis_event("TLS failed: %s", tls_err_note(TLS_ERR_BUSY));
}

// Reads the request line, up to TLS_REQUEST_WAIT. On BAD, *why is set.
static tlsreq_result read_request(int pda, session *s, size_t *used_len, const char **why)
{
    int64_t end = now_ms() + TLS_REQUEST_WAIT * 1000;
    s->req_len = 0;
    for (;;) {
        tlsreq_result r = tlsreq_parse(s->req, s->req_len, s->host, &s->port, used_len, why);
        if (r != TLSREQ_MORE) {
            return r;
        }
        int64_t left = end - now_ms();
        if (left <= 0) {
            *why = "no request in 10 s";
            return TLSREQ_BAD;
        }
        if (!wait_fd(pda, false, (int)left)) {
            continue;
        }
        int n = recv(pda, s->req + s->req_len, TLSREQ_LINE_MAX - s->req_len, 0);
        if (n == 0 || (n < 0 && !would_block())) {
            *why = "closed before the request ended";
            return TLSREQ_BAD;
        }
        if (n > 0) {
            s->req_len += (size_t)n;
        }
    }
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

// Lookup and TCP connect to the request's host, within ms. Returns the
// socket, or -1 with *e and *text set.
static int open_server(session *s, int ms, tls_err *e, const char **text)
{
    int64_t end = now_ms() + ms;
    char port[8];
    snprintf(port, sizeof(port), "%u", (unsigned)s->port);
    struct addrinfo hints = {.ai_family = AF_INET, .ai_socktype = SOCK_STREAM};
    struct addrinfo *ai = NULL;
    if (getaddrinfo(s->host, port, &hints, &ai) != 0 || !ai) {
        *e = TLS_ERR_DNS;
        *text = "name not found";
        return -1;
    }
    int fd = socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
    if (fd < 0) {
        freeaddrinfo(ai);
        *e = TLS_ERR_CONNECT;
        *text = "no socket free";
        return -1;
    }
    nonblocking(fd);
    int r = connect(fd, ai->ai_addr, ai->ai_addrlen);
    freeaddrinfo(ai);
    int so = r == 0 ? 0 : errno;
    if (so == EINPROGRESS) {
        int64_t left = end - now_ms();
        if (left <= 0 || !wait_fd(fd, true, (int)left)) {
            close(fd);
            *e = TLS_ERR_TIMEOUT;
            *text = "no answer from the server";
            return -1;
        }
        socklen_t len = sizeof(so);
        getsockopt(fd, SOL_SOCKET, SO_ERROR, &so, &len);
    }
    if (so) {
        close(fd);
        *e = tls_err_for_connect(so);
        *text = *e == TLS_ERR_NOWIFI ? "no route out" : so == ECONNREFUSED ? "connection refused"
                : "couldn't connect";
        return -1;
    }
    int one = 1, idle = KEEP_IDLE, intvl = KEEP_INTVL, cnt = KEEP_CNT;
    setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
    setsockopt(fd, SOL_SOCKET, SO_KEEPALIVE, &one, sizeof(one));
    setsockopt(fd, IPPROTO_TCP, TCP_KEEPIDLE, &idle, sizeof(idle));
    setsockopt(fd, IPPROTO_TCP, TCP_KEEPINTVL, &intvl, sizeof(intvl));
    setsockopt(fd, IPPROTO_TCP, TCP_KEEPCNT, &cnt, sizeof(cnt));
    return fd;
}

static const char *tls_fail_text(int ret)
{
    switch (ret) {
    case MBEDTLS_ERR_SSL_FATAL_ALERT_MESSAGE:
        return "alert from the server";
    case MBEDTLS_ERR_NET_CONN_RESET:
        return "reset by the server";
    case MBEDTLS_ERR_SSL_CONN_EOF:
    case 0:
        return "server closed";
    case MBEDTLS_ERR_SSL_HANDSHAKE_FAILURE:
        return "no common cipher";
    case MBEDTLS_ERR_SSL_ALLOC_FAILED:
        return "out of memory";
    default:
        return "handshake failed";
    }
}

// TLS setup and handshake, within ms. False with *e and *text set.
static bool handshake(session *s, int ms, tls_err *e, const char **text)
{
    int r = mbedtls_ctr_drbg_seed(&s->drbg, mbedtls_entropy_func, &s->entropy,
                                  (const unsigned char *)"pollen tls", 10);
    if (!r) {
        r = mbedtls_ssl_config_defaults(&s->conf, MBEDTLS_SSL_IS_CLIENT, MBEDTLS_SSL_TRANSPORT_STREAM,
                                        MBEDTLS_SSL_PRESET_DEFAULT);
    }
    if (!r) {
        // Always verified, against the bundle and the name.
        mbedtls_ssl_conf_authmode(&s->conf, MBEDTLS_SSL_VERIFY_REQUIRED);
        mbedtls_ssl_conf_rng(&s->conf, mbedtls_ctr_drbg_random, &s->drbg);
        mbedtls_ssl_conf_min_tls_version(&s->conf, MBEDTLS_SSL_VERSION_TLS1_2);
        r = esp_crt_bundle_attach(&s->conf) == ESP_OK ? 0 : MBEDTLS_ERR_SSL_ALLOC_FAILED;
    }
    if (!r) {
        r = mbedtls_ssl_setup(&s->ssl, &s->conf);
    }
    if (!r) {
        // SNI and the name the certificate must carry.
        r = mbedtls_ssl_set_hostname(&s->ssl, s->host);
    }
    if (r) {
        s->err = r;
        *e = TLS_ERR_TLS;
        *text = tls_fail_text(r);
        return false;
    }
    mbedtls_ssl_set_bio(&s->ssl, &s->srv, bio_send, bio_recv, NULL);
    int64_t end = now_ms() + ms;
    bool timed_out = false;
    while ((r = mbedtls_ssl_handshake(&s->ssl)) != 0) {
        if (r != MBEDTLS_ERR_SSL_WANT_READ && r != MBEDTLS_ERR_SSL_WANT_WRITE) {
            break;
        }
        int64_t left = end - now_ms();
        if (left <= 0) {
            timed_out = true;
            break;
        }
        wait_fd(s->srv, r == MBEDTLS_ERR_SSL_WANT_WRITE, left < 1000 ? (int)left : 1000);
    }
    if (r == 0) {
        return true;
    }
    s->err = r;
    *e = tls_err_for_handshake(r, timed_out);
    if (*e == TLS_ERR_CERT) {
        *text = tls_cert_why(mbedtls_ssl_get_verify_result(&s->ssl));
    } else if (*e == TLS_ERR_TIMEOUT) {
        *text = "TLS handshake timed out";
    } else {
        *text = tls_fail_text(r);
    }
    return false;
}

static bool call_gone(const slot *sl)
{
    pppserver_state ps;
    pppserver_status(&ps);
    return !ps.line || ps.peer_ip != sl->peer;
}

// Raw bytes both ways until something ends it.
static tls_end pump(session *s, int pda, const slot *sl)
{
    int64_t last = now_ms(), checked = last;
    for (;;) {
        bool moved = false, srv_rd = false, srv_wr = false;
        // Server to PDA: a new record only once the last one is out.
        if (s->down_len) {
            int n = send(pda, s->down + s->down_off, s->down_len, 0);
            if (n > 0) {
                s->down_off += (size_t)n;
                s->down_len -= (size_t)n;
                s->down_bytes += (uint32_t)n;
                moved = true;
            } else if (n < 0 && !would_block()) {
                return TLS_END_PDA_ERROR;
            }
        }
        if (!s->down_len) {
            s->down_off = 0;
            int r = mbedtls_ssl_read(&s->ssl, s->down, sizeof(s->down));
            if (r > 0) {
                s->down_len = (size_t)r;
                moved = true;
            } else if (r == 0 || r == MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY || r == MBEDTLS_ERR_SSL_CONN_EOF) {
                return TLS_END_SERVER_CLOSED;
            } else if (r == MBEDTLS_ERR_SSL_WANT_READ) {
                srv_rd = true;
            } else if (r == MBEDTLS_ERR_SSL_WANT_WRITE) {
                srv_wr = true;
            } else {
                s->err = r;
                return TLS_END_SERVER_ERROR;
            }
        }
        // PDA to server.
        if (s->up_len) {
            int r = mbedtls_ssl_write(&s->ssl, s->up + s->up_off, s->up_len);
            if (r > 0) {
                s->up_off += (size_t)r;
                s->up_len -= (size_t)r;
                s->up_bytes += (uint32_t)r;
                moved = true;
            } else if (r == MBEDTLS_ERR_SSL_WANT_WRITE) {
                srv_wr = true;
            } else if (r == MBEDTLS_ERR_SSL_WANT_READ) {
                srv_rd = true;
            } else {
                s->err = r;
                return TLS_END_SERVER_ERROR;
            }
        }
        if (!s->up_len) {
            s->up_off = 0;
            int n = recv(pda, s->up, sizeof(s->up), 0);
            if (n > 0) {
                s->up_len = (size_t)n;
                moved = true;
            } else if (n == 0) {
                return TLS_END_PDA_CLOSED;
            } else if (!would_block()) {
                return TLS_END_PDA_ERROR;
            }
        }
        int64_t t = now_ms();
        if (moved) {
            last = t;
        } else if (t - last >= (int64_t)TLS_IDLE_SECS * 1000) {
            return TLS_END_IDLE;
        }
        if (t - checked >= 1000) {
            checked = t;
            if (call_gone(sl)) {
                return TLS_END_CALL;
            }
        }
        if (moved) {
            continue;
        }
        fd_set rd, wr;
        FD_ZERO(&rd);
        FD_ZERO(&wr);
        if (!s->up_len) {
            FD_SET(pda, &rd);
        }
        if (s->down_len) {
            FD_SET(pda, &wr);
        }
        if (srv_rd) {
            FD_SET(s->srv, &rd);
        }
        if (srv_wr) {
            FD_SET(s->srv, &wr);
        }
        int top = (pda > s->srv ? pda : s->srv) + 1;
        struct timeval tv = {.tv_sec = 1, .tv_usec = 0};
        if (select(top, &rd, &wr, NULL, &tv) < 0 && errno != EINTR) {
            return TLS_END_PDA_ERROR;
        }
    }
}

static void run(const slot *sl, session *s)
{
    int pda = sl->pda;
    uint32_t id = sl->id;
    char target[TLSREQ_HOST_MAX + 8] = "-";
    nonblocking(pda);
    atomic_fetch_add(&total, 1);

    size_t line_len = 0;
    const char *why = "";
    if (read_request(pda, s, &line_len, &why) != TLSREQ_OK) {
        refuse(pda, id, target, TLS_ERR_BADREQ, why);
        return;
    }
    int64_t t0 = now_ms();
    snprintf(target, sizeof(target), "%s:%u", s->host, (unsigned)s->port);
    if (!offload_on) {
        refuse(pda, id, target, TLS_ERR_OFF, "TLS offload is off in Pollen's settings");
        return;
    }
    if (!wifi_connected()) {
        refuse(pda, id, target, TLS_ERR_NOWIFI, "Pollen isn't on Wi-Fi");
        return;
    }
    tls_err e;
    const char *text;
    int left = TLS_TOTAL_WAIT * 1000;
    s->srv = open_server(s, TLS_CONNECT_WAIT * 1000, &e, &text);
    if (s->srv < 0) {
        refuse(pda, id, target, e, text);
        return;
    }
    if (time(NULL) < TLS_CLOCK_MIN) {
        close(s->srv);
        refuse(pda, id, target, TLS_ERR_CLOCK, "clock not set");
        return;
    }
    left -= (int)(now_ms() - t0);
    if (left <= 0 || !handshake(s, left < TLS_CONNECT_WAIT * 1000 ? left : TLS_CONNECT_WAIT * 1000,
                                &e, &text)) {
        if (left <= 0) {
            e = TLS_ERR_TIMEOUT;
            text = "no TLS connection in 40 s";
        }
        close(s->srv);
        if (s->err) {
            ESP_LOGW(TAG, "#%lu mbedTLS -0x%04x", (unsigned long)id, (unsigned)-s->err);
        }
        refuse(pda, id, target, e, text);
        return;
    }
    if (!send_all(pda, "OK\r\n", 4, TLS_REQUEST_WAIT * 1000)) {
        mbedtls_ssl_close_notify(&s->ssl);
        close(s->srv);
        close_rst(pda);
        ESP_LOGW(TAG, "#%lu %s PDA gone before OK", (unsigned long)id, target);
        return;
    }
    ESP_LOGI(TAG, "#%lu %s OK in %lld ms, %s %s", (unsigned long)id, target, (long long)(now_ms() - t0),
             mbedtls_ssl_get_version(&s->ssl), mbedtls_ssl_get_ciphersuite(&s->ssl));
    // Anything the PDA sent after the request goes first.
    s->up_len = s->req_len - line_len;
    memcpy(s->up, s->req + line_len, s->up_len);

    tls_end end = pump(s, pda, sl);
    if (end == TLS_END_PDA_ERROR) {
        close_rst(s->srv);
    } else {
        if (end != TLS_END_SERVER_ERROR && end != TLS_END_SERVER_CLOSED) {
            mbedtls_ssl_close_notify(&s->ssl);
        }
        close(s->srv);
    }
    if (tls_end_resets_pda(end)) {
        close_rst(pda);
    } else {
        close_fin(pda);
    }
    if (end == TLS_END_SERVER_ERROR) {
        ESP_LOGW(TAG, "#%lu %s ended: %s (-0x%04x), %lu bytes up, %lu down, %lld s", (unsigned long)id,
                 target, tls_end_text(end), (unsigned)-s->err, (unsigned long)s->up_bytes,
                 (unsigned long)s->down_bytes, (long long)((now_ms() - t0) / 1000));
        uis_event("TLS failed: %s", tls_end_text(end));
    } else {
        ESP_LOGI(TAG, "#%lu %s ended: %s, %lu bytes up, %lu down, %lld s", (unsigned long)id, target,
                 tls_end_text(end), (unsigned long)s->up_bytes, (unsigned long)s->down_bytes,
                 (long long)((now_ms() - t0) / 1000));
    }
}

static void worker_task(void *arg)
{
    slot *sl = arg;
    for (;;) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        session *s = heap_caps_calloc(1, sizeof(session), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (!s) {
            close_rst(sl->pda);
            ESP_LOGE(TAG, "#%lu out of memory", (unsigned long)sl->id);
        } else {
            mbedtls_ssl_init(&s->ssl);
            mbedtls_ssl_config_init(&s->conf);
            mbedtls_ctr_drbg_init(&s->drbg);
            mbedtls_entropy_init(&s->entropy);
            s->srv = -1;
            run(sl, s);
            mbedtls_ssl_free(&s->ssl);
            mbedtls_ssl_config_free(&s->conf);
            mbedtls_ctr_drbg_free(&s->drbg);
            mbedtls_entropy_free(&s->entropy);
            heap_caps_free(s);
        }
        sl->pda = -1;
        portENTER_CRITICAL(&lock);
        tls_slot_give(&used, sl->index);
        portEXIT_CRITICAL(&lock);
    }
}

static void listen_task(void *arg)
{
    int ls = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    struct ifreq ifr = {0};
    pppserver_netif_name(ifr.ifr_name, sizeof(ifr.ifr_name));
    int one = 1;
    struct sockaddr_in addr = {.sin_family = AF_INET, .sin_port = htons(TLS_PORT),
                               .sin_addr.s_addr = htonl(INADDR_ANY)};
    // Bound to the PPP netif, so nothing from Wi-Fi reaches it.
    if (ls < 0 || setsockopt(ls, SOL_SOCKET, SO_BINDTODEVICE, &ifr, sizeof(ifr)) != 0 ||
        setsockopt(ls, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one)) != 0 ||
        bind(ls, (struct sockaddr *)&addr, sizeof(addr)) != 0 || listen(ls, 2) != 0) {
        ESP_LOGE(TAG, "can't listen on %s port %d (errno %d)", ifr.ifr_name, TLS_PORT, errno);
        if (ls >= 0) {
            close(ls);
        }
        vTaskSuspend(NULL);
    }
    ESP_LOGI(TAG, "listening on %s port %d, offload %s", ifr.ifr_name, TLS_PORT, offload_on ? "on" : "off");
    for (;;) {
        struct sockaddr_in peer;
        socklen_t len = sizeof(peer);
        int s = accept(ls, (struct sockaddr *)&peer, &len);
        if (s < 0) {
            vTaskDelay(pdMS_TO_TICKS(100));
            continue;
        }
        uint32_t id = atomic_fetch_add(&next_id, 1) + 1;
        portENTER_CRITICAL(&lock);
        int i = tls_slot_take(&used);
        portEXIT_CRITICAL(&lock);
        if (i < 0) {
            atomic_fetch_add(&total, 1);
            nonblocking(s);
            refuse_busy(s, id);
            continue;
        }
        slots[i].pda = s;
        slots[i].peer = peer.sin_addr.s_addr;
        slots[i].id = id;
        xTaskNotifyGive(slots[i].task);
    }
}

static void load_setting(void)
{
    nvs_handle_t h;
    uint8_t v = 0;
    if (nvs_open(NVS_NS, NVS_READONLY, &h) == ESP_OK) {
        if (nvs_get_u8(h, "tls", &v) != ESP_OK) {
            v = 0;
        }
        nvs_close(h);
    }
    offload_on = v != 0;
}

bool tls_offload_init(void)
{
    load_setting();
    // Checks the bundle once here, before sessions can race to do it.
    if (esp_crt_bundle_attach(NULL) != ESP_OK) {
        return false;
    }
    for (int i = 0; i < TLS_SESSIONS_MAX; i++) {
        slots[i].index = i;
        slots[i].pda = -1;
        // Core 0, away from the irda task. Priority under the bbs task.
        if (xTaskCreatePinnedToCoreWithCaps(worker_task, "tls", WORKER_STACK, &slots[i], 3,
                                            &slots[i].task, 0,
                                            MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) {
            return false;
        }
    }
    return xTaskCreatePinnedToCoreWithCaps(listen_task, "tls listen", LISTEN_STACK, NULL, 3, NULL, 0,
                                           MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) == pdPASS;
}
