// SPDX-License-Identifier: GPL-3.0-or-later
// Pollen as an IrLAP secondary: drives the MCP2122's 16XCLK from GPIO 7, runs
// UART1 to the Click and answers discovery and connects from a PDA. IrLMP
// serves IAS on LSAP 0. The OBEX server on LSAP 2 stores beamed objects in
// /data/inbox through the storage task; Tiny TP on the IrCOMM LSAP accepts
// connects and logs each SDU.
#include <stdio.h>
#include <string.h>
#include <stdbool.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "driver/gpio.h"
#include "driver/ledc.h"
#include "driver/uart.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "esp_rom_sys.h"
#include "irlap.h"
#include "irlmp.h"
#include "ias.h"
#include "tinytp.h"
#include "obex.h"
#include "sir.h"
#include "storage.h"

#define PIN_IR_TX  4   // to the Click's RX (MCP2122 TX input)
#define PIN_IR_RX  5   // from the Click's TX (MCP2122 RX output)
#define PIN_RST    6
#define PIN_CLK    7   // to MCP2122 pin 1 (16XCLK)
#define IR_UART    UART_NUM_1
#define APB_HZ     80000000u
#define CLK_MAX_HZ 1843200u   // MCP2122 16XCLK limit

// 1 logs every frame in and out (address, control, length) and echoes.
#define LOG_FRAMES 1

// Poll period for irlap timers, in ms. Needs CONFIG_FREERTOS_HZ=1000.
#define POLL_MS    2

static const char *TAG = "pollen";

// Owned by the irda task only. About 10.5 KB, 8 KB, 8.5 KB each and 4.5 KB.
static irlap ir;
static irlmp lmp;
static ias_server ias;
static tinytp obex_tp, ircomm_tp;
static obex obex_srv;

#define LSAP_OBEX   0x02
#define LSAP_IRCOMM 0x03
// SDU bytes logged, the rest only counted.
#define SDU_LOG_MAX 256
static QueueHandle_t uart_q;
static QueueHandle_t log_q;
static uint32_t cur_baud;

// Log records go to a low priority task so printing never holds up a reply.
enum {
    EV_RX, EV_TX, EV_ECHO, EV_DISCOVERY, EV_CONNECT_IND, EV_CONNECT, EV_DATA,
    EV_DISCONNECT, EV_BAUD, EV_OVERFLOW, EV_STATS, EV_IAS, EV_TTP_CONNECT, EV_SDU,
    EV_TTP_DISCONNECT, EV_OBEX_CONNECT, EV_OBEX_DISCONNECT, EV_PUT_BEGIN,
};

typedef struct {
    uint8_t kind;
    uint8_t a, c;
    uint8_t n;              // bytes in data
    uint32_t v1, v2, v3, v4;
    uint8_t data[32];
    char nick[IRLAP_MAX_NICKNAME + 1];
    char text[2 * IAS_MAX_NAME + 4];
} log_ev;

static void post(const log_ev *e)
{
    xQueueSend(log_q, e, 0);   // dropped if the log task is behind
}

static void hex(char *out, const uint8_t *p, int n)
{
    for (int i = 0; i < n; i++) {
        sprintf(out + i * 3, "%02x ", p[i]);
    }
    out[n ? n * 3 - 1 : 0] = 0;
}

static void log_task(void *arg)
{
    static const char *reasons[] = {"user", "remote", "timeout", "failed", "protocol"};
    log_ev e;
    char line[32 * 3 + 1];
    for (;;) {
        xQueueReceive(log_q, &e, portMAX_DELAY);
        switch (e.kind) {
        case EV_RX:
        case EV_TX:
            ESP_LOGI(TAG, "%s a=%02x c=%02x len=%u", e.kind == EV_RX ? "in " : "out",
                     e.a, e.c, (unsigned)e.v1);
            break;
        case EV_ECHO:
            ESP_LOGI(TAG, "echo of our own frame c=%02x len=%u (%u so far)", e.c,
                     (unsigned)e.v1, (unsigned)e.v2);
            break;
        case EV_DISCOVERY:
            hex(line, e.data, e.n);
            ESP_LOGI(TAG, "discovered by %08lx \"%s\" hints %s", (unsigned long)e.v1, e.nick, line);
            break;
        case EV_CONNECT_IND:
            ESP_LOGI(TAG, "connect request from %08lx", (unsigned long)e.v1);
            break;
        case EV_CONNECT:
            ESP_LOGI(TAG, "connected to %08lx at %lu", (unsigned long)e.v1, (unsigned long)e.v2);
            break;
        case EV_DATA:
            hex(line, e.data, e.n);
            ESP_LOGI(TAG, "data %u bytes: %s%s", (unsigned)e.v1, line, e.v1 > e.n ? " ..." : "");
            break;
        case EV_DISCONNECT:
            if (e.v1 == 5) {
                ESP_LOGI(TAG, "link reset by the primary");
            } else {
                ESP_LOGI(TAG, "disconnected (%s)", e.v1 < 5 ? reasons[e.v1] : "?");
            }
            break;
        case EV_BAUD:
            ESP_LOGI(TAG, "baud %lu, 16XCLK %lu Hz (want %lu)", (unsigned long)e.v1,
                     (unsigned long)e.v2, (unsigned long)e.v1 * 16);
            break;
        case EV_OVERFLOW:
            ESP_LOGW(TAG, "UART rx overflow, input flushed");
            break;
        case EV_STATS:
            ESP_LOGI(TAG, "SIR frames good %lu, bad FCS %lu, overrun %lu, aborted %lu",
                     (unsigned long)e.v1, (unsigned long)e.v2, (unsigned long)e.v3,
                     (unsigned long)e.v4);
            break;
        case EV_IAS:
            ESP_LOGI(TAG, "IAS query %s: %s", e.text,
                     e.v1 == IAS_SUCCESS ? "found" : e.v1 == IAS_NO_SUCH_CLASS ? "no such class"
                     : "no such attribute");
            break;
        case EV_TTP_CONNECT:
            hex(line, e.data, e.n);
            ESP_LOGI(TAG, "%s: Tiny TP connect, credit %lu, max SDU %lu, user data %s",
                     e.text, (unsigned long)e.v2, (unsigned long)e.v3, line);
            break;
        case EV_SDU:
            hex(line, e.data, e.n);
            if (e.v2 == 0) {
                ESP_LOGI(TAG, "%s: SDU %lu bytes: %s", e.text, (unsigned long)e.v1, line);
            } else {
                ESP_LOGI(TAG, "%s:   +%lu: %s", e.text, (unsigned long)e.v2, line);
            }
            break;
        case EV_TTP_DISCONNECT:
            ESP_LOGI(TAG, "%s: Tiny TP disconnected, reason %02lx", e.text, (unsigned long)e.v1);
            break;
        case EV_OBEX_CONNECT:
            ESP_LOGI(TAG, "OBEX connect, version %lu.%lu, max packet %lu", (unsigned long)e.v1 >> 4,
                     (unsigned long)e.v1 & 15, (unsigned long)e.v2);
            break;
        case EV_OBEX_DISCONNECT:
            ESP_LOGI(TAG, "OBEX disconnect");
            break;
        case EV_PUT_BEGIN:
            if (e.v1) {
                ESP_LOGW(TAG, "OBEX put \"%s\" refused (%02lx)", e.text, (unsigned long)e.v1);
            } else {
                ESP_LOGI(TAG, "OBEX put \"%s\", length %ld", e.text, (long)(int32_t)e.v2);
            }
            break;
        }
    }
}

// --- 16XCLK ---

// LEDC frequency to ask for so its 10.8 fixed point divider ends up rounded
// up, which keeps the clock at or below 16 x baud. LEDC rounds the divider to
// nearest, and this value lands just under the rounded-up one.
static uint32_t clock_request_hz(uint32_t baud)
{
    uint64_t src = (uint64_t)APB_HZ << 8;
    uint64_t per = 2ull * 16 * baud;   // 1-bit resolution: two counts per cycle
    uint64_t div = (src + per - 1) / per;
    return (uint32_t)(src / (2 * div));
}

static void start_clock(uint32_t baud)
{
    ledc_timer_config_t timer = {
        .speed_mode = LEDC_LOW_SPEED_MODE,
        .duty_resolution = LEDC_TIMER_1_BIT,
        .timer_num = LEDC_TIMER_0,
        .freq_hz = clock_request_hz(baud),
        .clk_cfg = LEDC_USE_APB_CLK,
    };
    ESP_ERROR_CHECK(ledc_timer_config(&timer));
    ledc_channel_config_t ch = {
        .gpio_num = PIN_CLK,
        .speed_mode = LEDC_LOW_SPEED_MODE,
        .channel = LEDC_CHANNEL_0,
        .timer_sel = LEDC_TIMER_0,
        .duty = 1,
    };
    ESP_ERROR_CHECK(ledc_channel_config(&ch));
    cur_baud = baud;
}

// --- irlap callbacks, all on the irda task ---

#if LOG_FRAMES
static sir_decoder rx_log_dec, tx_log_dec;
static uint8_t last_tx[64];
static size_t last_tx_len;
static uint32_t echoes;

static void log_frame(int kind, const uint8_t *f, size_t n)
{
    log_ev e = {.kind = kind, .a = f[0], .c = n > 1 ? f[1] : 0, .v1 = n};
    post(&e);
}
#endif

static void ir_send(void *user, const uint8_t *buf, size_t n)
{
    uart_write_bytes(IR_UART, buf, n);
#if LOG_FRAMES
    for (size_t i = 0; i < n; i++) {
        size_t fl = sir_decode_byte(&tx_log_dec, buf[i]);
        if (fl) {
            last_tx_len = fl;
            memcpy(last_tx, tx_log_dec.buf, fl < sizeof(last_tx) ? fl : sizeof(last_tx));
            log_frame(EV_TX, tx_log_dec.buf, fl);
        }
    }
#endif
}

static uint32_t ir_now_ms(void *user)
{
    return (uint32_t)(esp_timer_get_time() / 1000);
}

static uint32_t ir_random(void *user)
{
    return esp_random();
}

// Waits for our last byte to leave, then moves the clock and the UART
// together. The MCP2122 takes a clock change between bytes with no reset.
static void ir_set_baud(void *user, uint32_t baud)
{
    uart_wait_tx_done(IR_UART, pdMS_TO_TICKS(1000));
    if (cur_baud) {
        esp_rom_delay_us(1000000 / cur_baud + 1);   // one more bit time for the MCP2122
    }
    ESP_ERROR_CHECK(ledc_set_freq(LEDC_LOW_SPEED_MODE, LEDC_TIMER_0, clock_request_hz(baud)));
    ESP_ERROR_CHECK(uart_set_baudrate(IR_UART, baud));
    cur_baud = baud;
    uint32_t hz = ledc_get_freq(LEDC_LOW_SPEED_MODE, LEDC_TIMER_0);
    log_ev e = {.kind = EV_BAUD, .v1 = baud, .v2 = hz};
    post(&e);
    if (hz > CLK_MAX_HZ) {
        ESP_LOGE(TAG, "16XCLK %lu Hz is over the MCP2122 limit", (unsigned long)hz);
    }
}

static void on_discovery(void *user, const irlap_device *dev)
{
    log_ev e = {.kind = EV_DISCOVERY, .v1 = dev->addr, .n = dev->hint_len};
    memcpy(e.data, dev->hints, dev->hint_len);
    memcpy(e.nick, dev->nickname, sizeof(e.nick));
    e.nick[sizeof(e.nick) - 1] = 0;
    post(&e);
}

static bool on_connect_ind(void *user, uint32_t peer)
{
    log_ev e = {.kind = EV_CONNECT_IND, .v1 = peer};
    post(&e);
    return true;
}

static void on_connect(void *user, uint32_t peer, uint32_t baud)
{
    log_ev e = {.kind = EV_CONNECT, .v1 = peer, .v2 = baud};
    post(&e);
    irlmp_link_up(&lmp);
}

static void on_data(void *user, const uint8_t *data, size_t n)
{
    log_ev e = {.kind = EV_DATA, .v1 = n, .n = n < sizeof(e.data) ? n : sizeof(e.data)};
    memcpy(e.data, data, e.n);
    post(&e);
    irlmp_lap_data(&lmp, data, n);
}

static void on_disconnect(void *user, irlap_reason reason)
{
    log_ev e = {.kind = EV_DISCONNECT, .v1 = reason};
    post(&e);
    irlmp_link_down(&lmp);
}

// The primary reset the link: irlap dropped its queue, so IrLMP starts over.
static void on_reset(void *user)
{
    log_ev e = {.kind = EV_DISCONNECT, .v1 = 5};
    post(&e);
    irlmp_link_down(&lmp);
    irlmp_link_up(&lmp);
}

// --- IAS and Tiny TP users: log only for now. user is the service name. ---

static void on_ias_query(void *user, const char *cls, const char *name, uint8_t result)
{
    log_ev e = {.kind = EV_IAS, .v1 = result};
    snprintf(e.text, sizeof(e.text), "%s / %s", cls, name);
    post(&e);
}

static tinytp *tp_of(const char *name)
{
    return strcmp(name, "OBEX") == 0 ? &obex_tp : &ircomm_tp;
}

static bool tp_connect(void *user, const uint8_t *data, size_t n, uint8_t *reply, size_t *reply_len)
{
    const tinytp *t = tp_of(user);
    log_ev e = {.kind = EV_TTP_CONNECT, .v2 = t->send_credit, .v3 = t->peer_max_sdu,
                .n = n < sizeof(e.data) ? n : sizeof(e.data)};
    memcpy(e.data, data, e.n);
    snprintf(e.text, sizeof(e.text), "%s", (const char *)user);
    post(&e);
    *reply_len = 0;
    return true;
}

static void tp_data(void *user, const uint8_t *sdu, size_t n)
{
    // The first SDU_LOG_MAX bytes, a log line per 32.
    size_t shown = n < SDU_LOG_MAX ? n : SDU_LOG_MAX;
    size_t off = 0;
    do {
        log_ev e = {.kind = EV_SDU, .v1 = n, .v2 = off};
        e.n = shown - off < sizeof(e.data) ? shown - off : sizeof(e.data);
        memcpy(e.data, sdu + off, e.n);
        snprintf(e.text, sizeof(e.text), "%s", (const char *)user);
        post(&e);
        off += e.n;
    } while (off < shown);
}

static void tp_disconnect(void *user, uint8_t reason)
{
    log_ev e = {.kind = EV_TTP_DISCONNECT, .v1 = reason};
    snprintf(e.text, sizeof(e.text), "%s", (const char *)user);
    post(&e);
}

static const tinytp_ops tp_ops = {
    .connect_indication = tp_connect,
    .data_indication = tp_data,
    .disconnect_indication = tp_disconnect,
};

// --- OBEX server on Tiny TP. Each Tiny TP connect is a fresh OBEX stream. ---

static bool obex_send(void *user, const uint8_t *data, size_t n)
{
    return tinytp_send_stream(&obex_tp, data, n);
}

static void obex_connected(void *user, uint8_t version, uint16_t peer_max)
{
    log_ev e = {.kind = EV_OBEX_CONNECT, .v1 = version, .v2 = peer_max};
    post(&e);
}

static void obex_disconnected(void *user)
{
    log_ev e = {.kind = EV_OBEX_DISCONNECT};
    post(&e);
}

static int obex_put_begin(void *user, const char *name, const char *type, int64_t length)
{
    int r = storage_put_begin(name, type, length);
    log_ev e = {.kind = EV_PUT_BEGIN, .v1 = (uint32_t)r, .v2 = (uint32_t)length};
    snprintf(e.text, sizeof(e.text), "%s", name);
    post(&e);
    return r;
}

static void obex_put_data(void *user, const uint8_t *data, size_t n)
{
    storage_put_data(data, n);
}

static void obex_put_end(void *user, bool ok)
{
    storage_put_end(ok);
}

static int obex_put_ready(void *user)
{
    return storage_put_ready();
}

static const obex_ops obex_srv_ops = {
    .send = obex_send,
    .connect = obex_connected,
    .disconnect = obex_disconnected,
    .put_begin = obex_put_begin,
    .put_data = obex_put_data,
    .put_end = obex_put_end,
    .put_ready = obex_put_ready,
};

static bool obex_tp_connect(void *user, const uint8_t *data, size_t n, uint8_t *reply,
                            size_t *reply_len)
{
    tp_connect(user, data, n, reply, reply_len);
    obex_reset(&obex_srv);
    return true;
}

static void obex_tp_data(void *user, const uint8_t *sdu, size_t n)
{
    obex_rx(&obex_srv, sdu, n);
}

static void obex_tp_disconnect(void *user, uint8_t reason)
{
    tp_disconnect(user, reason);
    obex_reset(&obex_srv);
}

// After each PDU and each poll: sends a Put reply held for storage room.
static void obex_tp_pump(void *user)
{
    obex_resume(&obex_srv);
}

static const tinytp_ops obex_tp_ops = {
    .connect_indication = obex_tp_connect,
    .data_indication = obex_tp_data,
    .disconnect_indication = obex_tp_disconnect,
    .pump = obex_tp_pump,
};

static void start_services(void)
{
    static const uint8_t lmp_support[3] = {0x01, 0x00, 0x00};   // IrLMP 1.1, no options
    irlmp_init(&lmp, &ir);
    ias_server_init(&ias, &lmp);
    ias.on_query = on_ias_query;
    ias_add_string(&ias, "Device", "DeviceName", "Pollen");
    ias_add_octets(&ias, "Device", "IrLMPSupport", lmp_support, sizeof(lmp_support));
    ias_add_integer(&ias, "OBEX", "IrDA:TinyTP:LsapSel", LSAP_OBEX);
    ias_add_integer(&ias, "IrDA:IrCOMM", "IrDA:TinyTP:LsapSel", LSAP_IRCOMM);
    obex_init(&obex_srv, &obex_srv_ops, NULL);
    tinytp_init(&obex_tp, &lmp, LSAP_OBEX, &obex_tp_ops, (void *)"OBEX");
    tinytp_init(&ircomm_tp, &lmp, LSAP_IRCOMM, &tp_ops, (void *)"IrCOMM");
}

static const irlap_ops ops = {
    .send = ir_send,
    .now_ms = ir_now_ms,
    .set_baud = ir_set_baud,
    .random = ir_random,
    .discovery_indication = on_discovery,
    .connect_indication = on_connect_ind,
    .connect_confirm = on_connect,
    .data_indication = on_data,
    .disconnect_indication = on_disconnect,
    .reset_indication = on_reset,
};

// Device address from the low four bytes of the factory MAC.
static uint32_t device_addr(void)
{
    uint8_t mac[6];
    ESP_ERROR_CHECK(esp_efuse_mac_get_default(mac));
    uint32_t a = (uint32_t)mac[2] << 24 | (uint32_t)mac[3] << 16 | (uint32_t)mac[4] << 8 | mac[5];
    if (a == 0 || a == 0xffffffffu) {
        a = 0;   // irlap picks a random one
    }
    return a;
}

// --- The irda task: the only caller of irlap_* ---

static void feed(const uint8_t *buf, size_t n)
{
#if LOG_FRAMES
    // Logging only decodes and queues, so it costs microseconds before irlap.
    for (size_t i = 0; i < n; i++) {
        size_t fl = sir_decode_byte(&rx_log_dec, buf[i]);
        if (!fl) {
            continue;
        }
        size_t cmp = fl < sizeof(last_tx) ? fl : sizeof(last_tx);
        if (fl == last_tx_len && memcmp(rx_log_dec.buf, last_tx, cmp) == 0) {
            echoes++;
            log_ev e = {.kind = EV_ECHO, .c = rx_log_dec.buf[1], .v1 = fl, .v2 = echoes};
            post(&e);
        } else {
            log_frame(EV_RX, rx_log_dec.buf, fl);
        }
    }
#endif
    irlap_rx(&ir, buf, n);
}

static void irda_task(void *arg)
{
    irlap_config cfg = {
        .addr = device_addr(),
        // Hint byte 1: computer, with the extension bit. Byte 2: IrCOMM and OBEX.
        .hints = {0x84, 0x24},
        .hint_len = 2,
        .nickname = "Pollen",
        .baud_mask = IRLAP_BAUD_SIR_ALL,
        .min_turn_us = 1000,
    };
    irlap_init(&ir, &cfg, &ops, NULL);
    start_services();
#if LOG_FRAMES
    sir_decoder_init(&rx_log_dec);
    sir_decoder_init(&tx_log_dec);
#endif
    ESP_LOGI(TAG, "IrLAP secondary up, address %08lx, nickname \"%s\"",
             (unsigned long)irlap_addr(&ir), cfg.nickname);

    static uint8_t buf[1024];
    uint32_t stats_good = 0, stats_bad = 0;
    int64_t stats_at = esp_timer_get_time();
    uart_event_t ev;
    for (;;) {
        if (xQueueReceive(uart_q, &ev, pdMS_TO_TICKS(POLL_MS))) {
            switch (ev.type) {
            case UART_DATA:
                for (;;) {
                    int n = uart_read_bytes(IR_UART, buf, sizeof(buf), 0);
                    if (n <= 0) {
                        break;
                    }
                    feed(buf, n);
                }
                break;
            case UART_FIFO_OVF:
            case UART_BUFFER_FULL: {
                uart_flush_input(IR_UART);
                xQueueReset(uart_q);
                log_ev e = {.kind = EV_OVERFLOW};
                post(&e);
                break;
            }
            default:
                break;
            }
        }
        irlap_poll(&ir);
        irlmp_poll(&lmp);

        // Decoder counts every 10 s when they change.
        int64_t t = esp_timer_get_time();
        if (t - stats_at > 10000000) {
            stats_at = t;
            if (ir.dec.good != stats_good || ir.dec.bad_fcs != stats_bad) {
                stats_good = ir.dec.good;
                stats_bad = ir.dec.bad_fcs;
                log_ev e = {.kind = EV_STATS, .v1 = ir.dec.good, .v2 = ir.dec.bad_fcs,
                            .v3 = ir.dec.overrun, .v4 = ir.dec.aborted};
                post(&e);
            }
        }
    }
}

void app_main(void)
{
    gpio_reset_pin(PIN_RST);
    gpio_set_direction(PIN_RST, GPIO_MODE_OUTPUT);
    gpio_set_level(PIN_RST, 0);

    // 16XCLK is a CMOS input, so the pin should follow our own pull-up and
    // pull-down. If it doesn't, the wire is on a supply pad: don't drive it.
    gpio_reset_pin(PIN_CLK);
    gpio_set_direction(PIN_CLK, GPIO_MODE_INPUT);
    gpio_set_pull_mode(PIN_CLK, GPIO_PULLUP_ONLY);
    vTaskDelay(pdMS_TO_TICKS(5));
    int up = gpio_get_level(PIN_CLK);
    gpio_set_pull_mode(PIN_CLK, GPIO_PULLDOWN_ONLY);
    vTaskDelay(pdMS_TO_TICKS(5));
    int down = gpio_get_level(PIN_CLK);
    gpio_set_pull_mode(PIN_CLK, GPIO_FLOATING);
    ESP_LOGI(TAG, "GPIO %d probe: %d with pull-up, %d with pull-down", PIN_CLK, up, down);
    if (!(up == 1 && down == 0)) {
        ESP_LOGE(TAG, "GPIO %d looks tied to %s, not starting the clock", PIN_CLK, up ? "3V3" : "GND");
        for (;;) {
            vTaskDelay(portMAX_DELAY);
        }
    }

    start_clock(9600);
    ESP_LOGI(TAG, "16XCLK %lu Hz for 9600", (unsigned long)ledc_get_freq(LEDC_LOW_SPEED_MODE, LEDC_TIMER_0));

    uart_config_t ucfg = {
        .baud_rate = 9600,
        .data_bits = UART_DATA_8_BITS,
        .parity = UART_PARITY_DISABLE,
        .stop_bits = UART_STOP_BITS_1,
        .flow_ctrl = UART_HW_FLOWCTRL_DISABLE,
        .source_clk = UART_SCLK_DEFAULT,
    };
    // tx buffer holds a whole encoded frame so send never blocks on the wire.
    ESP_ERROR_CHECK(uart_driver_install(IR_UART, 8192, 8192, 32, &uart_q, 0));
    ESP_ERROR_CHECK(uart_param_config(IR_UART, &ucfg));
    ESP_ERROR_CHECK(uart_set_pin(IR_UART, PIN_IR_TX, PIN_IR_RX, UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE));
    // Data event after 3 idle symbols, so a frame is handled right after its EOF,
    // and every IRLAP_RX_CHUNK bytes, so irlap sees a frame coming in before
    // its timers run out.
    ESP_ERROR_CHECK(uart_set_rx_timeout(IR_UART, 3));
    ESP_ERROR_CHECK(uart_set_rx_full_threshold(IR_UART, IRLAP_RX_CHUNK));

    // Log the clock at each SIR speed once while still in reset, then go back to 9600.
    static const uint32_t bauds[] = {19200, 38400, 57600, 115200};
    for (int i = 0; i < 4; i++) {
        ESP_ERROR_CHECK(ledc_set_freq(LEDC_LOW_SPEED_MODE, LEDC_TIMER_0, clock_request_hz(bauds[i])));
        ESP_LOGI(TAG, "16XCLK %lu Hz for %lu", (unsigned long)ledc_get_freq(LEDC_LOW_SPEED_MODE, LEDC_TIMER_0),
                 (unsigned long)bauds[i]);
    }
    ESP_ERROR_CHECK(ledc_set_freq(LEDC_LOW_SPEED_MODE, LEDC_TIMER_0, clock_request_hz(9600)));
    cur_baud = 9600;

    // Out of reset with the clock already running.
    vTaskDelay(pdMS_TO_TICKS(10));
    gpio_set_level(PIN_RST, 1);
    vTaskDelay(pdMS_TO_TICKS(10));
    uart_flush_input(IR_UART);

    // Before the irda task: storage writes stall the cache, so they happen
    // in the storage task. CONFIG_UART_ISR_IN_IRAM keeps UART1 receiving
    // meanwhile.
    storage_init();

    log_q = xQueueCreate(64, sizeof(log_ev));
    xTaskCreate(log_task, "irlog", 4096, NULL, 2, NULL);
    xTaskCreate(irda_task, "irda", 8192, NULL, 10, NULL);
}
