// SPDX-License-Identifier: GPL-3.0-or-later
// The IR host link over USB CDC and over TLS on Wi-Fi. See hostlink.h.
//
// TinyUSB's callbacks only wake the irhost task; it reads the port, runs the
// sessions (irhost.c) and writes the replies. The network session's bytes
// come and go through two rings the irtcp task fills and drains, so only
// that task touches its TLS connection. It also checks the port every
// 100 ms, so a closed port, unplug or suspended bus ends the session and a
// silent host loses its claim. In sync mode it also sends the PDA's bytes
// and events in order (irh_sync_deliver) and CREDIT as the down ring drains.
#include "hostlink.h"
#include <stdatomic.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "esp_app_desc.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "tinyusb.h"
#include "tinyusb_cdc_acm.h"
#include "tusb.h"
#include "uistate.h"

static const char *TAG = "irhost";

#define CDC_PORT TINYUSB_CDC_ACM_0
// A message is sent whole or not at all: a host that takes none of it for
// this long has stopped reading, and its session ends as if it closed.
#define WRITE_STALL_MS 5000
// The PDA's bytes for the host. The PDA is held once less than UP_FULL is
// free: Tiny TP credit it already has (7 PDUs of up to 2 KB) still fits.
#define UP_SIZE (32 * 1024)
#define UP_FULL (16 * 1024)
#define EVENTS 16
// Raw mode: RX, TX_DONE and the rest from the irda task, whole messages.
#define RAWUP_SIZE (16 * 1024)
// The network session: bytes from the host, and Pollen's whole messages
// for it.
#define TCPIN_SIZE (8 * 1024)
#define TCPOUT_SIZE (32 * 1024)

static TaskHandle_t task;
// Held while the session runs and while hostlink_status copies it.
static SemaphoreHandle_t mux;
static irh_owner owner;
static irh_session usb;
static atomic_bool started;
static volatile bool cdc_on; // the USB port exists (Computer mode)
// gen << 16 | holder << 8 | mode, written under mux after each session step.
static atomic_uint owner_word;
// hostlink_take_back's gen, with bit 16 set while it waits.
static atomic_uint take_back_req;
static uint32_t write_drops;
// The USB host stopped reading: the session is closed and stays closed
// until DTR goes off.
static bool usb_stalled;
// Sync mode. up: irda task writes, irhost task reads. down: the other way.
static bytering up, down;
// A new sync claim's start in down: the irda task skips what's before it.
static atomic_uint down_skip;
static QueueHandle_t events;
static uint8_t *sync_out;
static atomic_uint lost;
// The host's LINE: rate, then lines | seq << 8.
static atomic_uint host_rate, host_line;
static unsigned host_line_seen;
// Raw mode. rawq: irhost task writes, irda task reads. rawup: the other way.
static raw_queue rawq;
static bytering rawup;
static atomic_uint rawup_lost;
static void (*raw_wake_fn)(void);
// The network session. tcpin: irtcp task writes, irhost task reads.
// tcpout: the other way. tcp_gen counts connections that passed KEY; the
// irhost task opens a new session when it changes, from tcpin's position
// tcp_in_start, and then sets tcp_out_gen and tcp_out_start, so the irtcp
// task sends nothing a session before wrote.
static irh_session tcp;
static bytering tcpin, tcpout;
static atomic_uint tcp_gen, tcp_in_start, tcp_out_gen, tcp_out_start;
static atomic_bool tcp_up;
static unsigned tcp_seen;           // irhost task's
static unsigned tcp_out_skipped;    // irtcp task's
static uint32_t tcp_write_drops;
// tcp_gen of a network session that stopped reading; the irtcp task drops
// that connection.
static atomic_uint tcp_stalled_gen = UINT32_MAX;
static void (*tcp_wake_fn)(void);

static void publish(void)
{
    atomic_store(&owner_word, (unsigned)owner.gen << 16 | (unsigned)owner.holder << 8 | owner.mode);
}

hostlink_owner_t hostlink_owner(void)
{
    unsigned w = atomic_load(&owner_word);
    return (hostlink_owner_t){(uint8_t)(w >> 8), (uint8_t)w, (uint16_t)(w >> 16)};
}

bool hostlink_host_owns_ir(void)
{
    return hostlink_owner().holder != IRH_HOLDER_NONE;
}

void hostlink_take_back(uint16_t gen)
{
    if (atomic_load(&started)) {
        atomic_store(&take_back_req, 0x10000u | gen);
        xTaskNotifyGive(task);
    }
}

void hostlink_status(hostlink_status_t *out)
{
    memset(out, 0, sizeof(*out));
    out->started = atomic_load(&started);
    out->owner = hostlink_owner();
    if (!out->started) {
        return;
    }
    xSemaphoreTake(mux, portMAX_DELAY);
    out->usb_port = cdc_on;
    out->port_open = usb.open;
    out->hello = usb.hello;
    out->n = usb.n;
    out->write_drops = write_drops;
    out->tcp_open = tcp.open;
    out->tcp_hello = tcp.hello;
    out->tcp_n = tcp.n;
    out->tcp_write_drops = tcp_write_drops;
    const irh_session *h = owner.holder == IRH_HOLDER_TCP ? &tcp : &usb;
    out->link_up = h->link_up;
    out->link_kind = h->link_kind;
    out->up_waiting = (uint32_t)bytering_used(&up);
    out->raw_queued = rawq.in - __atomic_load_n(&rawq.out, __ATOMIC_ACQUIRE);
    xSemaphoreGive(mux);
    out->lost = atomic_load(&lost);
    out->raw_lost = atomic_load(&rawup_lost);
}

// --- Session I/O, on the irhost task ---

// Waits for room while the port stays open. After WRITE_STALL_MS with no
// progress the session is marked stalled and the irhost task closes it; it
// sends nothing more.
static void usb_write(void *ctx, const uint8_t *data, size_t n)
{
    TickType_t last = xTaskGetTickCount();
    while (n && !usb_stalled) {
        size_t k = tinyusb_cdcacm_write_queue(CDC_PORT, data, n);
        data += k;
        n -= k;
        if (!n) {
            break;
        }
        tud_cdc_n_write_flush(CDC_PORT);
        if (k) {
            last = xTaskGetTickCount();
        }
        if (!tud_cdc_n_connected(CDC_PORT)) {
            break;
        }
        if (xTaskGetTickCount() - last > pdMS_TO_TICKS(WRITE_STALL_MS)) {
            usb_stalled = true;
            ESP_LOGW(TAG, "USB host stopped reading, session ended");
            break;
        }
        vTaskDelay(1);
    }
    write_drops += n;
}

static bool pollen_busy(void *ctx)
{
    uistate us;
    uis_get(&us);
    return us.linked || us.beaming || us.call_active;
}

// The network session's writes: whole messages into tcpout, waiting while
// the connection is up for the irtcp task to make room. After
// WRITE_STALL_MS the session is marked stalled: the irhost task closes it,
// the irtcp task drops the connection and nothing more is sent.
static void tcp_write(void *ctx, const uint8_t *data, size_t n)
{
    TickType_t start = xTaskGetTickCount();
    unsigned g = tcp_seen;
    for (;;) {
        if (atomic_load(&tcp_stalled_gen) == g || !atomic_load(&tcp_up) || atomic_load(&tcp_gen) != g ||
            n > TCPOUT_SIZE) {
            tcp_write_drops += n;
            break;
        }
        if (bytering_put(&tcpout, data, n)) {
            break;
        }
        if (xTaskGetTickCount() - start > pdMS_TO_TICKS(WRITE_STALL_MS)) {
            ESP_LOGW(TAG, "network host stopped reading, session ended");
            atomic_store(&tcp_stalled_gen, g);
            continue;
        }
        if (tcp_wake_fn) {
            tcp_wake_fn();
        }
        vTaskDelay(1);
    }
    if (tcp_wake_fn) {
        tcp_wake_fn();
    }
}

// The session that has the IR, or the USB one when nobody has: sync and raw
// traffic goes to it, and to nobody when it holds no claim.
static irh_session *holder_session(void)
{
    return owner.holder == IRH_HOLDER_TCP ? &tcp : &usb;
}

// --- Sync mode: the irda task's side ---

static void post(irh_sync_event *e)
{
    e->pos = bytering_head(&up);
    if (xQueueSend(events, e, 0) != pdTRUE) {
        atomic_fetch_add(&lost, 1);
    }
    xTaskNotifyGive(task);
}

void hostlink_sync_up(uint8_t kind, uint32_t addr, const uint8_t *hints, uint8_t hint_len,
                      const char *name)
{
    if (!atomic_load(&started)) {
        return;
    }
    irh_sync_event e = {.type = IRH_EV_LINK_UP, .code = kind, .addr = addr};
    e.hint_len = hint_len > IRH_HINTS_MAX ? IRH_HINTS_MAX : hint_len;
    if (e.hint_len) {
        memcpy(e.hints, hints, e.hint_len);
    }
    snprintf(e.name, sizeof(e.name), "%s", name ? name : "");
    post(&e);
}

void hostlink_sync_rx(const uint8_t *data, size_t n)
{
    if (!atomic_load(&started)) {
        return;
    }
    if (!bytering_put(&up, data, n)) {
        atomic_fetch_add(&lost, (unsigned)n);
    }
    xTaskNotifyGive(task);
}

bool hostlink_sync_full(void)
{
    return atomic_load(&started) && bytering_room(&up) < UP_FULL;
}

void hostlink_sync_down(uint8_t reason)
{
    if (atomic_load(&started)) {
        irh_sync_event e = {.type = IRH_EV_LINK_DOWN, .code = reason};
        post(&e);
    }
}

void hostlink_sync_line(uint8_t lines, uint32_t rate)
{
    if (atomic_load(&started)) {
        irh_sync_event e = {.type = IRH_EV_LINE, .code = lines, .rate = rate};
        post(&e);
    }
}

size_t hostlink_down_peek(const uint8_t **data)
{
    if (!atomic_load(&started)) {
        return 0;
    }
    bytering_skip_to(&down, atomic_load(&down_skip));
    return bytering_peek(&down, data);
}

void hostlink_down_consume(size_t n)
{
    if (n) {
        bytering_consume(&down, n);
        xTaskNotifyGive(task);
    }
}

bool hostlink_host_line(uint8_t *lines, uint32_t *rate)
{
    unsigned w = atomic_load(&host_line);
    if (w >> 8 == host_line_seen) {
        return false;
    }
    host_line_seen = w >> 8;
    *lines = (uint8_t)w;
    *rate = atomic_load(&host_rate);
    return true;
}

// --- Sync mode: the session's side, on the irhost task ---

static void sync_data(void *ctx, const uint8_t *d, size_t n)
{
    // room was checked first, so it fits.
    bytering_put(&down, d, n);
}

static size_t sync_room(void *ctx)
{
    return bytering_room(&down);
}

// Producer side of down, so the skip is left to the irda task's peek. DATA
// for the new claim only follows its LINK_UP, which the irda task posts
// after it has looked at the claim and skipped.
static void sync_new_claim(void *ctx)
{
    atomic_store(&down_skip, bytering_head(&down));
}

static void sync_line(void *ctx, uint8_t lines, uint32_t rate)
{
    atomic_store(&host_rate, rate);
    unsigned seq = (atomic_load(&host_line) >> 8) + 1;
    atomic_store(&host_line, (seq & 0xffffff) << 8 | lines);
}

// The PDA's bytes and events to the host, in order. The ring's head is read
// before the queue is found empty, so no byte after a waiting event goes
// ahead of it.
static void sync_pump(void)
{
    uint32_t limit = up.tail + (uint32_t)bytering_used(&up);
    irh_session *s = holder_session();
    irh_sync_event e;
    bool blocked = false;
    while (xQueuePeek(events, &e, 0) == pdTRUE) {
        if (!irh_sync_deliver(s, &up, &e)) {
            blocked = true;
            break;
        }
        xQueueReceive(events, &e, 0);
    }
    if (!blocked) {
        irh_sync_flush(s, &up, limit);
    }
    irh_sync_tick(s);
}

// --- Raw mode ---

raw_queue *hostlink_raw_queue(void)
{
    return atomic_load(&started) ? &rawq : NULL;
}

void hostlink_raw_set_wake(void (*fn)(void))
{
    raw_wake_fn = fn;
}

void hostlink_raw_send(const uint8_t *msg, size_t n)
{
    if (!atomic_load(&started)) {
        return;
    }
    if (!bytering_put(&rawup, msg, n)) {
        atomic_fetch_add(&rawup_lost, 1);
    }
    xTaskNotifyGive(task);
}

static void raw_wake(void *ctx)
{
    if (raw_wake_fn) {
        raw_wake_fn();
    }
}

// The irda task's raw messages to the host while it holds a raw claim.
// They're put whole, so all that's waiting is whole messages; anything left
// from a claim that has gone is dropped.
static void raw_pump(void)
{
    irh_session *s = holder_session();
    if (!irh_raw_claimed(s) || !s->open || !s->hello) {
        bytering_skip_to(&rawup, bytering_head(&rawup));
        return;
    }
    size_t left = bytering_used(&rawup);
    while (left) {
        const uint8_t *p;
        size_t k = bytering_peek(&rawup, &p);
        if (k > left) {
            k = left;
        }
        s->io.write(s->io.ctx, p, k);
        bytering_consume(&rawup, k);
        left -= k;
    }
}

// --- The network session: the irtcp task's side ---

void hostlink_tcp_set_wake(void (*fn)(void))
{
    tcp_wake_fn = fn;
}

void hostlink_tcp_begin(void)
{
    if (!atomic_load(&started)) {
        return;
    }
    atomic_store(&tcp_in_start, bytering_head(&tcpin));
    atomic_fetch_add(&tcp_gen, 1);
    atomic_store(&tcp_up, true);
    xTaskNotifyGive(task);
}

void hostlink_tcp_end(void)
{
    if (atomic_load(&started)) {
        atomic_store(&tcp_up, false);
        xTaskNotifyGive(task);
    }
}

size_t hostlink_tcp_room(void)
{
    return atomic_load(&started) ? bytering_room(&tcpin) : 0;
}

bool hostlink_tcp_put(const uint8_t *d, size_t n)
{
    if (!atomic_load(&started) || !bytering_put(&tcpin, d, n)) {
        return false;
    }
    xTaskNotifyGive(task);
    return true;
}

size_t hostlink_tcp_peek(const uint8_t **data)
{
    unsigned g = atomic_load(&tcp_gen);
    if (!atomic_load(&started) || atomic_load(&tcp_out_gen) != g) {
        return 0;
    }
    if (tcp_out_skipped != g) {
        bytering_skip_to(&tcpout, atomic_load(&tcp_out_start));
        tcp_out_skipped = g;
    }
    return bytering_peek(&tcpout, data);
}

void hostlink_tcp_consume(size_t n)
{
    if (n) {
        bytering_consume(&tcpout, n);
    }
}

// On the irhost task, under mux: opens and closes the network session as
// the irtcp task says, and feeds it.
static void tcp_step(uint64_t now)
{
    unsigned g = atomic_load(&tcp_gen);
    bool up_now = atomic_load(&tcp_up);
    if (up_now && g != tcp_seen) {
        tcp_seen = g;
        if (tcp.open) {
            irh_close(&tcp);
        }
        bytering_skip_to(&tcpin, atomic_load(&tcp_in_start));
        atomic_store(&tcp_out_start, bytering_head(&tcpout));
        atomic_store(&tcp_out_gen, g);
        ESP_LOGI(TAG, "network session started");
        irh_open(&tcp, now);
    } else if (!up_now && tcp.open) {
        ESP_LOGI(TAG, "network session ended%s", irh_claimed(&tcp) ? ", claim dropped" : "");
        irh_close(&tcp);
    }
    if (!tcp.open) {
        return;
    }
    size_t left = bytering_used(&tcpin);
    while (left) {
        const uint8_t *p;
        size_t k = bytering_peek(&tcpin, &p);
        if (k > left) {
            k = left;
        }
        irh_feed(&tcp, p, k, (uint64_t)esp_timer_get_time());
        bytering_consume(&tcpin, k);
        left -= k;
    }
    irh_tick(&tcp, (uint64_t)esp_timer_get_time());
}

// Under mux, after the sessions step: a session whose host stopped reading
// ends now, as if its port closed.
static void end_stalled(void)
{
    if (usb_stalled && usb.open) {
        ESP_LOGI(TAG, "USB session ended%s", irh_claimed(&usb) ? ", claim dropped" : "");
        irh_close(&usb);
    }
    if (tcp.open && atomic_load(&tcp_stalled_gen) == tcp_seen) {
        ESP_LOGI(TAG, "network session ended%s", irh_claimed(&tcp) ? ", claim dropped" : "");
        irh_close(&tcp);
    }
}

bool hostlink_tcp_stalled(void)
{
    return atomic_load(&tcp_stalled_gen) == atomic_load(&tcp_gen);
}

static void cdc_event(int itf, cdcacm_event_t *event)
{
    xTaskNotifyGive(task);
}

static void irhost_task(void *arg)
{
    static uint8_t rx[CONFIG_TINYUSB_CDC_RX_BUFSIZE];
    for (;;) {
        ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(100));
        bool connected = cdc_on && tud_cdc_n_connected(CDC_PORT);
        if (!connected) {
            usb_stalled = false;
        }
        bool open = connected && !usb_stalled;
        uint64_t now = (uint64_t)esp_timer_get_time();
        hostlink_owner_t before = hostlink_owner();
        xSemaphoreTake(mux, portMAX_DELAY);
        if (open && !usb.open) {
            // No flush here: a host may send HELLO in the same moment it
            // raises DTR. Bytes from while the port was closed were already
            // thrown away below, and the parser hunts for HELLO anyway.
            ESP_LOGI(TAG, "USB port opened");
            irh_open(&usb, now);
        } else if (!open && usb.open) {
            ESP_LOGI(TAG, "USB port closed%s", irh_claimed(&usb) ? ", claim dropped" : "");
            irh_close(&usb);
        }
        if (open) {
            size_t n;
            while (tinyusb_cdcacm_read(CDC_PORT, rx, sizeof(rx), &n) == ESP_OK && n) {
                irh_feed(&usb, rx, n, (uint64_t)esp_timer_get_time());
            }
            irh_tick(&usb, (uint64_t)esp_timer_get_time());
        } else if (connected) {
            // Stalled: what the host sends is thrown away until DTR goes off.
            tud_cdc_n_read_flush(CDC_PORT);
        } else if (cdc_on) {
            tud_cdc_n_read_flush(CDC_PORT);
        }
        tcp_step(now);
        unsigned tb = atomic_exchange(&take_back_req, 0);
        if (tb && owner.holder != IRH_HOLDER_NONE && owner.gen == (uint16_t)tb) {
            ESP_LOGI(TAG, "Pollen took the IR back");
            irh_take_back(holder_session());
        }
        sync_pump();
        raw_pump();
        end_stalled();
        if (open) {
            tud_cdc_n_write_flush(CDC_PORT);
        }
        publish();
        xSemaphoreGive(mux);
        hostlink_owner_t after = hostlink_owner();
        if (after.gen != before.gen || after.holder != before.holder) {
            // The irda task starts or stops raw mode.
            raw_wake(NULL);
        }
        if (after.holder != before.holder || after.mode != before.mode) {
            if (after.holder) {
                uis_event("Computer has IR");
                ESP_LOGI(TAG, "IR claimed over %s, %s", after.holder == IRH_HOLDER_TCP ? "Wi-Fi" : "USB",
                         irh_mode_name(after.mode));
            } else {
                uis_event("IR back with Pollen");
                ESP_LOGI(TAG, "IR released");
            }
        }
    }
}

bool hostlink_start(bool usb_port)
{
    // CAPS: SIR speeds, raw and the sync modes.
    static irh_caps caps = {IRH_BAUDS_SIR, RAW_TX_QUEUE, RAW_ECHO_GUARD_US,
                            IRH_MODES_RAW | IRH_MODES_SYNC, NULL};
    caps.firmware = esp_app_get_description()->version;
    // Buffers in PSRAM; neither task touches flash.
    const uint32_t ps = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;
    uint8_t *buf = heap_caps_malloc(IRH_MAX_PAYLOAD, ps);
    sync_out = heap_caps_malloc(IRH_HDR + IRH_MAX_PAYLOAD, ps);
    uint8_t *up_buf = heap_caps_malloc(UP_SIZE, ps);
    uint8_t *down_buf = heap_caps_malloc(IRH_SYNC_WINDOW, ps);
    uint8_t *rawq_buf = heap_caps_malloc(RAW_RING_SIZE, ps);
    uint8_t *rawup_buf = heap_caps_malloc(RAWUP_SIZE, ps);
    uint8_t *tcp_buf = heap_caps_malloc(IRH_MAX_PAYLOAD, ps);
    uint8_t *tcpin_buf = heap_caps_malloc(TCPIN_SIZE, ps);
    uint8_t *tcpout_buf = heap_caps_malloc(TCPOUT_SIZE, ps);
    mux = xSemaphoreCreateMutex();
    events = xQueueCreate(EVENTS, sizeof(irh_sync_event));
    if (!buf || !sync_out || !up_buf || !down_buf || !rawq_buf || !rawup_buf || !tcp_buf || !tcpin_buf ||
        !tcpout_buf || !mux || !events) {
        return false;
    }
    bytering_init(&tcpin, tcpin_buf, TCPIN_SIZE);
    bytering_init(&tcpout, tcpout_buf, TCPOUT_SIZE);
    bytering_init(&up, up_buf, UP_SIZE);
    bytering_init(&down, down_buf, IRH_SYNC_WINDOW);
    rawq_init(&rawq, rawq_buf, RAW_RING_SIZE, RAW_TX_QUEUE);
    bytering_init(&rawup, rawup_buf, RAWUP_SIZE);
    irh_io io = {.write = usb_write, .pollen_busy = pollen_busy};
    irh_session_init(&usb, IRH_HOLDER_USB, &owner, &caps, &io, buf);
    irh_sync_io sio = {.data = sync_data, .room = sync_room, .line = sync_line, .new_claim = sync_new_claim};
    irh_session_sync(&usb, &sio, sync_out);
    irh_raw_io rio = {.q = &rawq, .wake = raw_wake};
    irh_session_raw(&usb, &rio);
    // The network session shares the rings: only the holder uses them, and
    // sync_out is scratch for one call at a time.
    irh_io tio = {.write = tcp_write, .pollen_busy = pollen_busy};
    irh_session_init(&tcp, IRH_HOLDER_TCP, &owner, &caps, &tio, tcp_buf);
    irh_session_sync(&tcp, &sio, sync_out);
    irh_session_raw(&tcp, &rio);
    // Internal stack: small, and safe while the storage task writes flash.
    if (xTaskCreate(irhost_task, "irhost", 4096, NULL, 4, &task) != pdPASS) {
        return false;
    }
    if (!usb_port) {
        atomic_store(&started, true);
        return true;
    }
    tinyusb_config_cdcacm_t acm = {
        .cdc_port = CDC_PORT,
        .callback_rx = cdc_event,
        .callback_line_state_changed = cdc_event,
    };
    esp_err_t err = tinyusb_cdcacm_init(&acm);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "CDC port didn't start: %s", esp_err_to_name(err));
        atomic_store(&started, true);
        return false;
    }
    cdc_on = true;
    atomic_store(&started, true);
    return true;
}
