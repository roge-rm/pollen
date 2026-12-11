// SPDX-License-Identifier: GPL-3.0-or-later
// See bbs.h. Each dial gets a number (gen) from the irda task; the bbs task
// answers for that gen only, so a late answer for a dial given up since is
// ignored.
#include "bbs.h"
#include <errno.h>
#include <fcntl.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "lwip/netdb.h"
#include "lwip/sockets.h"
#include "bytering.h"
#include "phonebook.h"
#include "phonefile.h"
#include "telnet.h"

static const char *TAG = "bbs";

// A few seconds at 115200 each way, in PSRAM if there is. The PDA is held
// back with UP_HEADROOM still free: what it may send after that is up to 7
// Tiny TP PDUs of at most 2 KB each.
#define UP_SIZE 32768
#define DOWN_SIZE 16384
#define UP_HEADROOM 16384
// Socket reads and writes at a time.
#define CHUNK 512
// How often the bbs task looks at the rings and for a stop while connected.
#define IO_WAIT_MS 10

// up: the PDA's bytes, irda task to bbs task. down: the BBS's, back.
static bytering up, down;
static TaskHandle_t task;
static phonebook *book;          // the bbs task's, in PSRAM
static portMUX_TYPE lock = portMUX_INITIALIZER_UNLOCKED;

// Irda task to bbs task, under lock.
static uint32_t dial_gen, stop_gen;
static char dial_number[256];
static bool dial_routed;         // dial_entry is where it goes
static phonebook_entry dial_entry;
static uint32_t dial_up_pos;     // up's head at the dial

// Bbs task to irda task, under lock.
static uint32_t res_gen;
static modem_result res_code;
static bool res_data;
static uint32_t res_down_pos;    // down's head when the connection came up
static uint32_t closed_gen;      // the BBS closed this call
static char name[40];
static bool connected;

static atomic_uint bytes_in, bytes_out, drops, calls;

// Irda task only.
static uint32_t gen;             // the latest dial
static uint32_t stopped;         // the latest dial given up
static uint32_t res_seen;
static bool online;
static uint32_t local_gen;       // a dial refused here, settled by bbs_pump

// --- Irda task ---

bool bbs_dial(void *user, const char *number)
{
    (void)user;
    if (!task) {
        return false;
    }
    online = false;
    // The internet and refusals are answered here from the copy. If it's
    // being changed right now, the bbs task routes the dial instead.
    phonebook_entry e;
    phonebook_route r = PHONEBOOK_BBS;
    bool bad, routed = true;
    if (phonebook_dial_host(number, &e, &bad)) {
        r = bad ? PHONEBOOK_REFUSE : PHONEBOOK_BBS;
    } else {
        routed = phonefile_try_route(number, &e, &r);
    }
    if (routed && r == PHONEBOOK_PPP) {
        return false;
    }
    gen++;
    if (routed && r == PHONEBOOK_REFUSE) {
        local_gen = gen;
        return true;
    }
    portENTER_CRITICAL(&lock);
    dial_gen = gen;
    strlcpy(dial_number, number, sizeof(dial_number));
    dial_routed = routed;
    if (routed) {
        dial_entry = e;
    }
    dial_up_pos = bytering_head(&up);
    portEXIT_CRITICAL(&lock);
    xTaskNotifyGive(task);
    return true;
}

void bbs_rx(void *user, const uint8_t *data, size_t n)
{
    (void)user;
    if (!online) {
        return;
    }
    if (!bytering_put(&up, data, n)) {
        atomic_fetch_add(&drops, n);
    }
}

bool bbs_data_full(void *user)
{
    (void)user;
    return bytering_room(&up) < UP_HEADROOM;
}

void bbs_stop(void *user)
{
    (void)user;
    online = false;
    stopped = gen;
    portENTER_CRITICAL(&lock);
    stop_gen = gen;
    portEXIT_CRITICAL(&lock);
    if (task) {
        xTaskNotifyGive(task);
    }
}

void bbs_pump(dialup *d)
{
    if (!task) {
        return;
    }
    portENTER_CRITICAL(&lock);
    uint32_t rg = res_gen, cg = closed_gen, pos = res_down_pos;
    modem_result code = res_code;
    bool data = res_data;
    portEXIT_CRITICAL(&lock);
    if (local_gen) {
        if (local_gen == gen && stopped != gen) {
            dialup_dial_done(d, MODEM_NO_CARRIER, false);
        }
        local_gen = 0;
    }
    if (rg != res_seen) {
        res_seen = rg;
        if (rg == gen && stopped != gen) {
            if (code == MODEM_CONNECT && data) {
                bytering_skip_to(&down, pos);
                online = true;
            }
            dialup_dial_done(d, code, data);
        }
    }
    if (!online) {
        return;
    }
    for (;;) {
        size_t room = dialup_send_room(d);
        const uint8_t *p;
        size_t n = bytering_peek(&down, &p);
        if (!room || !n) {
            break;
        }
        size_t sent = dialup_send(d, p, n < room ? n : room);
        bytering_consume(&down, sent);
        if (!sent) {
            break;
        }
    }
    // Only once CONNECT is out: a hang-up before that would be ignored and
    // leave a call with nothing behind it.
    if (cg == gen && d->phase == DIALUP_DATA && !bytering_used(&down)) {
        online = false;
        dialup_hang_up(d);
    }
}

// --- Bbs task ---

static void answer(uint32_t g, modem_result code, bool data)
{
    portENTER_CRITICAL(&lock);
    res_gen = g;
    res_code = code;
    res_data = data;
    res_down_pos = bytering_head(&down);
    portEXIT_CRITICAL(&lock);
}

// The dial g was given up, or a newer one came.
static bool dropped(uint32_t g)
{
    portENTER_CRITICAL(&lock);
    bool d = stop_gen == g || dial_gen != g;
    portEXIT_CRITICAL(&lock);
    return d;
}

// Connects to e, giving up if the dial is. Returns the socket, or -1 with
// *code the result for the PDA.
static int open_socket(uint32_t g, const phonebook_entry *e, modem_result *code)
{
    *code = MODEM_NO_CARRIER;
    char port[8];
    snprintf(port, sizeof(port), "%u", (unsigned)e->port);
    struct addrinfo hints = {.ai_family = AF_INET, .ai_socktype = SOCK_STREAM};
    struct addrinfo *ai = NULL;
    int err = getaddrinfo(e->host, port, &hints, &ai);
    if (err || !ai) {
        ESP_LOGW(TAG, "can't look up %s (%d)", e->host, err);
        return -1;
    }
    if (dropped(g)) {
        freeaddrinfo(ai);
        return -1;
    }
    int s = socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
    if (s < 0) {
        freeaddrinfo(ai);
        ESP_LOGW(TAG, "no socket (errno %d)", errno);
        return -1;
    }
    fcntl(s, F_SETFL, fcntl(s, F_GETFL, 0) | O_NONBLOCK);
    int r = connect(s, ai->ai_addr, ai->ai_addrlen);
    freeaddrinfo(ai);
    if (r != 0 && errno != EINPROGRESS) {
        ESP_LOGW(TAG, "connect to %s failed (errno %d)", e->host, errno);
        *code = errno == ECONNREFUSED ? MODEM_BUSY : MODEM_NO_CARRIER;
        close(s);
        return -1;
    }
    // Waits in short steps so a hang-up while connecting is seen.
    for (int waited = 0; r != 0; waited += 100) {
        if (dropped(g)) {
            close(s);
            return -1;
        }
        if (waited >= BBS_CONNECT_MS) {
            ESP_LOGW(TAG, "%s didn't answer in %d s", e->host, BBS_CONNECT_MS / 1000);
            close(s);
            return -1;
        }
        fd_set w;
        FD_ZERO(&w);
        FD_SET(s, &w);
        struct timeval tv = {.tv_sec = 0, .tv_usec = 100000};
        if (select(s + 1, NULL, &w, NULL, &tv) > 0) {
            int so = 0;
            socklen_t len = sizeof(so);
            getsockopt(s, SOL_SOCKET, SO_ERROR, &so, &len);
            if (so) {
                ESP_LOGW(TAG, "connect to %s failed (errno %d)", e->host, so);
                *code = so == ECONNREFUSED ? MODEM_BUSY : MODEM_NO_CARRIER;
                close(s);
                return -1;
            }
            r = 0;
        }
    }
    int one = 1;
    setsockopt(s, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
    return s;
}

// What dial g reaches, for a dial the irda task couldn't route: the answer
// is given for anything but a BBS, which fills *e.
static bool route(uint32_t g, const char *number, phonebook_entry *e)
{
    bool bad;
    phonebook_route r;
    if (phonebook_dial_host(number, e, &bad)) {
        r = bad ? PHONEBOOK_REFUSE : PHONEBOOK_BBS;
    } else {
        phonefile_cached(book);
        r = phonebook_route_dial(book, number, e);
    }
    switch (r) {
    case PHONEBOOK_PPP:
        ESP_LOGI(TAG, "%s: not in the phone book, internet", number);
        answer(g, MODEM_CONNECT, false);
        return false;
    case PHONEBOOK_REFUSE:
        ESP_LOGI(TAG, "%s: %s, NO CARRIER", number, bad ? "can't use that host" : "not listed (strict)");
        answer(g, MODEM_NO_CARRIER, false);
        return false;
    default:
        return true;
    }
}

typedef struct {
    int sock;
    uint32_t g;
    telnet tn;
    // Bytes for the BBS: encoded PDA bytes and Telnet answers.
    uint8_t tx[2 * CHUNK + 8];
    size_t tx_len;
} call;

static void hang_up(call *c, bool by_bbs)
{
    close(c->sock);
    c->sock = -1;
    portENTER_CRITICAL(&lock);
    connected = false;
    if (by_bbs) {
        closed_gen = c->g;
    }
    portEXIT_CRITICAL(&lock);
    ESP_LOGI(TAG, "call ended%s, %lu bytes in, %lu out", by_bbs ? " by the BBS" : "",
             (unsigned long)atomic_load(&bytes_in), (unsigned long)atomic_load(&bytes_out));
}

static void dial(call *c, uint32_t g, const char *number, const phonebook_entry *routed,
                 uint32_t up_pos)
{
    phonebook_entry e;
    if (routed) {
        e = *routed;
    } else if (!route(g, number, &e)) {
        return;
    }
    ESP_LOGI(TAG, "%s: %s, %s:%u%s", number, e.name, e.host, (unsigned)e.port,
             e.raw ? " raw" : "");
    if (dropped(g)) {
        return;
    }
    modem_result code;
    int s = open_socket(g, &e, &code);
    if (s < 0) {
        if (!dropped(g)) {
            answer(g, code, false);
        }
        return;
    }
    if (dropped(g)) {
        close(s);
        return;
    }
    c->sock = s;
    c->g = g;
    c->tx_len = 0;
    telnet_init(&c->tn, e.raw);
    bytering_skip_to(&up, up_pos);
    atomic_store(&bytes_in, 0);
    atomic_store(&bytes_out, 0);
    atomic_fetch_add(&calls, 1);
    portENTER_CRITICAL(&lock);
    strlcpy(name, e.name, sizeof(name));
    connected = true;
    portEXIT_CRITICAL(&lock);
    ESP_LOGI(TAG, "connected to %s", e.host);
    answer(g, MODEM_CONNECT, true);
}

// One pass of moving bytes; false once the connection has gone.
static bool io(call *c)
{
    static uint8_t in[CHUNK], out[CHUNK], reply[CHUNK + 3];
    if (c->tx_len < CHUNK) {
        const uint8_t *p;
        size_t n = bytering_peek(&up, &p);
        if (n) {
            size_t taken;
            c->tx_len += telnet_to_server(&c->tn, p, n, c->tx + c->tx_len,
                                          sizeof(c->tx) - c->tx_len, &taken);
            bytering_consume(&up, taken);
        }
        // A CR that ended the chunk waits for the next byte, unless there's none.
        if (!bytering_used(&up)) {
            c->tx_len += telnet_flush_to_server(&c->tn, c->tx + c->tx_len, sizeof(c->tx) - c->tx_len);
        }
    }
    size_t room = bytering_room(&down);
    size_t space = sizeof(c->tx) - c->tx_len;
    size_t want = room < CHUNK ? room : CHUNK;
    if (space < want + 3) {
        want = space > 3 ? space - 3 : 0;
    }
    if (!want && !c->tx_len) {
        vTaskDelay(pdMS_TO_TICKS(IO_WAIT_MS));
        return true;
    }
    fd_set r, w;
    FD_ZERO(&r);
    FD_ZERO(&w);
    if (want) {
        FD_SET(c->sock, &r);
    }
    if (c->tx_len) {
        FD_SET(c->sock, &w);
    }
    struct timeval tv = {.tv_sec = 0, .tv_usec = IO_WAIT_MS * 1000};
    if (select(c->sock + 1, &r, &w, NULL, &tv) <= 0) {
        return true;
    }
    if (FD_ISSET(c->sock, &w)) {
        int n = send(c->sock, c->tx, c->tx_len, 0);
        if (n > 0) {
            memmove(c->tx, c->tx + n, c->tx_len - (size_t)n);
            c->tx_len -= (size_t)n;
            atomic_fetch_add(&bytes_out, (unsigned)n);
        } else if (errno != EAGAIN && errno != EWOULDBLOCK) {
            return false;
        }
    }
    if (FD_ISSET(c->sock, &r)) {
        int n = recv(c->sock, in, want, 0);
        if (n == 0) {
            return false;
        }
        if (n < 0) {
            return errno == EAGAIN || errno == EWOULDBLOCK;
        }
        atomic_fetch_add(&bytes_in, (unsigned)n);
        size_t reply_len;
        size_t len = telnet_from_server(&c->tn, in, (size_t)n, out, reply, &reply_len);
        bytering_put(&down, out, len);
        memcpy(c->tx + c->tx_len, reply, reply_len);
        c->tx_len += reply_len;
    }
    return true;
}

static void bbs_task(void *arg)
{
    static call c = {.sock = -1};
    static char number[sizeof(dial_number)];
    static phonebook_entry entry;
    uint32_t handled = 0;
    for (;;) {
        portENTER_CRITICAL(&lock);
        uint32_t g = dial_gen, s = stop_gen, up_pos = dial_up_pos;
        bool routed = dial_routed;
        if (g != handled) {
            memcpy(number, dial_number, sizeof(number));
            entry = dial_entry;
        }
        portEXIT_CRITICAL(&lock);
        if (c.sock >= 0 && (s == c.g || g != c.g)) {
            hang_up(&c, false);
        }
        if (g != handled) {
            handled = g;
            if (s != g) {
                dial(&c, g, number, routed ? &entry : NULL, up_pos);
            }
            continue;
        }
        if (c.sock < 0) {
            ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
            continue;
        }
        if (!io(&c)) {
            hang_up(&c, true);
        }
    }
}

bool bbs_init(void)
{
    uint8_t *mem = heap_caps_malloc(UP_SIZE + DOWN_SIZE, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    book = heap_caps_malloc(sizeof(phonebook), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!mem || !book) {
        heap_caps_free(mem);
        heap_caps_free(book);
        book = NULL;
        return false;
    }
    bytering_init(&up, mem, UP_SIZE);
    bytering_init(&down, mem + UP_SIZE, DOWN_SIZE);
    // Waits on DNS and connects; lwIP and Wi-Fi run above it.
    return xTaskCreate(bbs_task, "bbs", 4096, NULL, 4, &task) == pdPASS;
}

void bbs_status(bbs_state *st)
{
    portENTER_CRITICAL(&lock);
    st->connected = connected;
    strlcpy(st->name, connected ? name : "", sizeof(st->name));
    portEXIT_CRITICAL(&lock);
    st->bytes_in = atomic_load(&bytes_in);
    st->bytes_out = atomic_load(&bytes_out);
    st->drops = atomic_load(&drops);
    st->calls = atomic_load(&calls);
}
