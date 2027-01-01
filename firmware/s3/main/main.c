// SPDX-License-Identifier: GPL-3.0-or-later
// Pollen as an IrLAP secondary: drives the MCP2122's 16XCLK from GPIO 7, runs
// UART1 to the Click and answers discovery and connects from a PDA. IrLMP
// serves IAS on LSAP 0. The OBEX server on LSAP 2 stores beamed objects in
// /data/inbox through the storage task. IrCOMM on LSAP 3 (3-wire raw on 4)
// answers as an IR modem or a direct link (dialup.h), and once the call is up
// the line carries PPP to lwIP, out to the internet over Wi-Fi with NAPT
// (pppserver.h, wifi.h), or to a BBS from the phone book over Telnet
// (bbs.h, phonebook.h). A serial console on UART0 lists the files and sends
// one to a PDA (beam.h), as IrLAP primary for the length of the send, and
// sets up Wi-Fi. The storage partition is also a USB drive; storage.h says
// who has it when.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <ctype.h>
#include <stdbool.h>
#include <dirent.h>
#include <sys/stat.h>
#include <time.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "driver/gpio.h"
#include "driver/ledc.h"
#include "led.h"
#include "pair.h"
#include "tls.h"
#include "webproxy.h"
#include "tlsreq.h"
#include "driver/uart.h"
#include "driver/uart_vfs.h"
#include "hal/uart_ll.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "esp_rom_sys.h"
#include "esp_heap_caps.h"
#include "esp_netif.h"
#include "nvs_flash.h"
#include "lwip/ip4_addr.h"
#include "irlap.h"
#include "irlmp.h"
#include "ias.h"
#include "tinytp.h"
#include "obex.h"
#include "dialup.h"
#include "beam.h"
#include "sir.h"
#include "storage.h"
#include "fatname.h"
#include "cmdargs.h"
#include "pppserver.h"
#include "bbs.h"
#include "phonebook.h"
#include "phonefile.h"
#include "wifi.h"
#include "ui.h"
#include "uistate.h"
#include "control.h"
#include "web.h"
#include "webform.h"
#include "usbhost.h"
#include "hostlink.h"
#include "irtcp.h"
#include "rawlink.h"

#define PIN_IR_TX  4   // to the Click's RX (MCP2122 TX input)
#define PIN_IR_RX  5   // from the Click's TX (MCP2122 RX output)
#define PIN_RST    6
#define PIN_CLK    7   // to MCP2122 pin 1 (16XCLK)
#define IR_UART    UART_NUM_1
#define APB_HZ     80000000u
#define CLK_MAX_HZ 1843200u   // MCP2122 16XCLK limit

// 1 logs every frame in and out (address, control, length) and echoes.
#define LOG_FRAMES 1
// 1 logs the first bytes of each chunk of PPP from the PDA.
#define LOG_PPP_RX 0

// Poll period for irlap timers, in ms. Needs CONFIG_FREERTOS_HZ=1000.
#define POLL_MS    2

static const char *TAG = "pollen";

// Owned by the irda task only. About 10.5 KB, 8 KB, 8.5 KB, 13.5 KB and 4.5 KB.
static irlap ir;
static irlmp lmp;
static ias_server ias;
static tinytp obex_tp;
static dialup dial;
static obex obex_srv;
static beam bm;

#define LSAP_OBEX   0x02
#define LSAP_IRCOMM 0x03
#define LSAP_IRCOMM_RAW 0x04
static QueueHandle_t uart_q;
static QueueHandle_t log_q;
static QueueHandle_t cmd_q;   // console and screen to irda task
static uint32_t cur_baud;

// Log records go to a low priority task so printing never holds up a reply.
enum {
    EV_RX, EV_TX, EV_ECHO, EV_DISCOVERY, EV_CONNECT_IND, EV_CONNECT, EV_DATA,
    EV_DISCONNECT, EV_BAUD, EV_OVERFLOW, EV_STATS, EV_IAS, EV_TTP_CONNECT, EV_DIALUP, EV_PPP_RX,
    EV_TTP_DISCONNECT, EV_OBEX_CONNECT, EV_OBEX_DISCONNECT, EV_PUT_BEGIN,
    EV_DATA_OUT, EV_FOUND, EV_SEND_STAGE, EV_SEND_PROGRESS, EV_SEND_DONE, EV_SEND_ERROR,
    EV_LAP_STATS, EV_SEND_RESTART, EV_LOSSY, EV_LOSSY_NAME,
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
            ESP_LOGI(TAG, "link: frame %lu bytes, peer window %lu, max turn %lu ms, peer min turn %lu us",
                     (unsigned long)(e.v3 & 0xffff), (unsigned long)(e.v3 >> 16),
                     (unsigned long)(e.v4 & 0xffff), (unsigned long)(e.v4 >> 16));
            break;
        case EV_DATA:
            hex(line, e.data, e.n);
            ESP_LOGI(TAG, "data %u bytes: %s%s", (unsigned)e.v1, line, e.v1 > e.n ? " ..." : "");
            break;
        case EV_DATA_OUT:
            hex(line, e.data, e.n);
            ESP_LOGI(TAG, "data out %u bytes: %s%s", (unsigned)e.v1, line,
                     e.v1 > e.n ? " ..." : "");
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
        case EV_LAP_STATS: {
            // data: resent, resent but not counted, stale replies (uint32 each).
            uint32_t more[3];
            memcpy(more, e.data, sizeof(more));
            ESP_LOGI(TAG, "IrLAP I frames sent %lu (resent %lu, not counted %lu), early re-polls %lu,"
                     " F-timer ran out %lu, early re-poll backoffs %lu, stale replies %lu",
                     (unsigned long)e.v1, (unsigned long)more[0], (unsigned long)more[1],
                     (unsigned long)e.v2, (unsigned long)e.v3, (unsigned long)e.v4,
                     (unsigned long)more[2]);
            break;
        }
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
        case EV_DIALUP:
            switch (e.v1) {
            case DIALUP_EV_OPEN:
                ESP_LOGI(TAG, "IrCOMM connect, %s", e.v2 == IRCOMM_RAW ? "3-wire raw" : "cooked");
                break;
            case DIALUP_EV_CLOSE:
                ESP_LOGI(TAG, "IrCOMM closed");
                break;
            case DIALUP_EV_COMMAND:
                ESP_LOGI(TAG, "modem: AT%s", e.text);
                break;
            case DIALUP_EV_RESULT:
                if (e.v2 == MODEM_CONNECT) {
                    ESP_LOGI(TAG, "modem: CONNECT, call up");
                } else {
                    ESP_LOGI(TAG, "modem:   %s", e.text);
                }
                break;
            case DIALUP_EV_DIRECT:
                ESP_LOGI(TAG, "IrCOMM direct link (%s)", e.text);
                break;
            case DIALUP_EV_PPP:
                ESP_LOGI(TAG, "line: PPP starts%s", e.v2 ? ", login prompt skipped" : "");
                break;
            case DIALUP_EV_HANGUP:
                ESP_LOGI(TAG, "line: hang up");
                break;
            case DIALUP_EV_DATA:
                ESP_LOGI(TAG, "line: BBS call");
                break;
            case DIALUP_EV_SYNC:
                ESP_LOGI(TAG, "IrCOMM to the computer, %s sync", e.text);
                break;
            case DIALUP_EV_SYNC_END:
                ESP_LOGI(TAG, "IrCOMM to the computer ended (%s)",
                         e.v2 == DIALUP_SYNC_CLOSED ? "PDA closed it"
                         : e.v2 == DIALUP_SYNC_LOST ? "link lost" : "released");
                break;
            case DIALUP_EV_LOSSY_DROP:
                ESP_LOGW(TAG, "IR: dial-up lossy after %lu frames, hanging up so it redials at %u",
                         (unsigned long)e.v2, (unsigned)IRLAP_LOSSY_BAUD);
                break;
            }
            break;
        case EV_PPP_RX:
            hex(line, e.data, e.n);
            ESP_LOGI(TAG, "PPP in %lu bytes: %s%s", (unsigned long)e.v1, line,
                     e.v1 > e.n ? " ..." : "");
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
        case EV_FOUND:
            ESP_LOGI(TAG, "send: discovery found %lu device(s)%s", (unsigned long)e.v1,
                     e.v2 ? ", air busy" : "");
            break;
        case EV_SEND_STAGE: {
            static const char *stages[] = {"idle", "discovering", "connecting", "looking up OBEX",
                                           "opening Tiny TP", "sending", "closing"};
            if (e.v1 == BEAM_CONNECTING) {
                hex(line, e.data, e.n);
                ESP_LOGI(TAG, "send: connecting to %08lx \"%s\" hints %s", (unsigned long)e.v2,
                         e.nick, line);
            } else {
                ESP_LOGI(TAG, "send: %s", e.v1 < 7 ? stages[e.v1] : "?");
            }
            break;
        }
        case EV_SEND_PROGRESS:
            ESP_LOGI(TAG, "send: %lu of %lu bytes", (unsigned long)e.v1, (unsigned long)e.v2);
            break;
        case EV_SEND_DONE:
            if (e.v1 == BEAM_OK) {
                ESP_LOGI(TAG, "send: %s sent, %lu bytes in %lu ms", e.text, (unsigned long)e.v3,
                         (unsigned long)e.v4);
            } else if (e.v2) {
                ESP_LOGW(TAG, "send: %s failed: %s (OBEX %02lx)", e.text,
                         beam_result_text(e.v1), (unsigned long)e.v2);
            } else {
                ESP_LOGW(TAG, "send: %s failed: %s", e.text, beam_result_text(e.v1));
            }
            break;
        case EV_SEND_ERROR:
            ESP_LOGW(TAG, "send: %s", e.text);
            break;
        case EV_LOSSY:
            if (e.v2) {
                ESP_LOGW(TAG, "IR: %08lx lost %lu of %lu frames at %lu, %u at most from now on",
                         (unsigned long)e.v1, (unsigned long)e.v3, (unsigned long)e.v4,
                         (unsigned long)e.v2, (unsigned)IRLAP_LOSSY_BAUD);
            } else {
                ESP_LOGW(TAG, "IR: %08lx lossy, %u at most from now on", (unsigned long)e.v1,
                         (unsigned)IRLAP_LOSSY_BAUD);
            }
            break;
        case EV_LOSSY_NAME:
            ESP_LOGW(TAG, "IR: %08lx \"%s\" capped at %u (matched by name)", (unsigned long)e.v1,
                     e.nick, (unsigned)IRLAP_LOSSY_BAUD);
            break;
        case EV_SEND_RESTART:
            ESP_LOGW(TAG, "send: link lossy at %lu (%lu of %lu resent), trying again at %u",
                     (unsigned long)e.v1, (unsigned long)e.v2, (unsigned long)e.v3,
                     (unsigned)BEAM_SLOW_BAUD);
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
            // An I frame: log the LM-PDU it carries, resends included.
            if (fl > 2 && (tx_log_dec.buf[1] & 1) == 0) {
                log_ev e = {.kind = EV_DATA_OUT, .v1 = fl - 2};
                e.n = fl - 2 < sizeof(e.data) ? fl - 2 : sizeof(e.data);
                memcpy(e.data, tx_log_dec.buf + 2, e.n);
                post(&e);
            }
        }
    }
#endif
}

// IR speed cap from the console's irspeed, in NVS `pollen`/`irspeed`. The
// irda task applies it to the next connection or discovery.
#define NVS_NS_POLLEN "pollen"
static const uint32_t ir_speeds[] = {9600, 19200, 38400, 57600, 115200};
static volatile uint32_t ir_speed_cap = 115200;

static bool ir_speed_valid(uint32_t b)
{
    for (size_t i = 0; i < sizeof(ir_speeds) / sizeof(ir_speeds[0]); i++) {
        if (ir_speeds[i] == b) {
            return true;
        }
    }
    return false;
}

// IRLAP_BAUD_* bits for every speed up to cap.
static uint8_t ir_speed_mask(uint32_t cap)
{
    uint8_t m = 0;
    for (size_t i = 0; i < sizeof(ir_speeds) / sizeof(ir_speeds[0]); i++) {
        if (ir_speeds[i] <= cap) {
            m |= (uint8_t)(IRLAP_BAUD_9600 << i);
        }
    }
    return m;
}

static void ir_speed_load(void)
{
    nvs_handle_t h;
    uint32_t v;
    if (nvs_open(NVS_NS_POLLEN, NVS_READONLY, &h) == ESP_OK) {
        if (nvs_get_u32(h, "irspeed", &v) == ESP_OK && ir_speed_valid(v)) {
            ir_speed_cap = v;
        }
        nvs_close(h);
    }
}

// From a task with an internal RAM stack (the console): NVS writes stop the
// flash cache.
static bool ir_speed_save(uint32_t b)
{
    nvs_handle_t h;
    if (!ir_speed_valid(b) || nvs_open(NVS_NS_POLLEN, NVS_READWRITE, &h) != ESP_OK) {
        return false;
    }
    bool ok = nvs_set_u32(h, "irspeed", b) == ESP_OK && nvs_commit(h) == ESP_OK;
    nvs_close(h);
    if (ok) {
        ir_speed_cap = b;
    }
    return ok;
}

uint32_t control_ir_speed(void)
{
    return ir_speed_cap;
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
    uis_baud(baud);
    uint32_t hz = ledc_get_freq(LEDC_LOW_SPEED_MODE, LEDC_TIMER_0);
    log_ev e = {.kind = EV_BAUD, .v1 = baud, .v2 = hz};
    post(&e);
    if (hz > CLK_MAX_HZ) {
        ESP_LOGE(TAG, "16XCLK %lu Hz is over the MCP2122 limit", (unsigned long)hz);
    }
}

// The last device that discovered us, for its nickname when it connects.
static irlap_device last_seen;

static void on_discovery(void *user, const irlap_device *dev)
{
    last_seen = *dev;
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

// A discovery the screen asked for (CMD_DISCOVER): its id, tries so far,
// and a retry due from the irda task's loop (not from irlap's callback).
#define FIND_TRIES 3
static uint32_t find_id;
static int find_tries;
static bool find_retry;

static void on_discovery_confirm(void *user, const irlap_device *devs, int n, bool media_busy)
{
    if (beam_busy(&bm) || find_id) {
        log_ev e = {.kind = EV_FOUND, .v1 = n, .v2 = media_busy};
        post(&e);
    }
    beam_discovery_confirm(&bm, devs, n, media_busy);
    if (find_id && !beam_busy(&bm)) {
        if (n == 0 && find_tries < FIND_TRIES) {
            find_retry = true;
        } else {
            uis_found(find_id, devs, n, media_busy);
            find_id = 0;
        }
    }
}

static void lossy_copy_update(void);

static void on_connect(void *user, uint32_t peer, uint32_t baud)
{
    lossy_copy_update();   // the connection may have refreshed an entry
    log_ev e = {.kind = EV_CONNECT, .v1 = peer, .v2 = baud,
                .v3 = ir.qos.tx_data_size | (uint32_t)ir.qos.peer_window << 16,
                .v4 = ir.qos.tx_max_turn_ms | (uint32_t)ir.qos.peer_min_turn_us << 16};
    post(&e);
    const char *nick = beam_busy(&bm) ? bm.dev.nickname
                       : last_seen.addr == peer ? last_seen.nickname : "";
    uis_link_up(nick, baud);
    irlmp_link_up(&lmp);
    beam_link_up(&bm);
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
    uis_link_down();
    dialup_lap_down(&dial, reason == IRLAP_REASON_REMOTE);
    irlmp_link_down(&lmp);
    beam_link_down(&bm, reason);
}

// The primary reset the link: irlap dropped its queue, so IrLMP starts over.
static void on_reset(void *user)
{
    log_ev e = {.kind = EV_DISCONNECT, .v1 = 5};
    post(&e);
    dialup_lap_down(&dial, false);
    irlmp_link_down(&lmp);
    irlmp_link_up(&lmp);
}

// --- IAS and OBEX Tiny TP logs. user is the service name. ---

static void on_ias_query(void *user, const char *cls, const char *name, uint8_t result)
{
    log_ev e = {.kind = EV_IAS, .v1 = result};
    snprintf(e.text, sizeof(e.text), "%s / %s", cls, name);
    post(&e);
}

static bool tp_connect(void *user, const uint8_t *data, size_t n, uint8_t *reply, size_t *reply_len)
{
    const tinytp *t = &obex_tp;
    log_ev e = {.kind = EV_TTP_CONNECT, .v2 = t->send_credit, .v3 = t->peer_max_sdu,
                .n = n < sizeof(e.data) ? n : sizeof(e.data)};
    memcpy(e.data, data, e.n);
    snprintf(e.text, sizeof(e.text), "%s", (const char *)user);
    post(&e);
    *reply_len = 0;
    return true;
}

static void tp_disconnect(void *user, uint8_t reason)
{
    log_ev e = {.kind = EV_TTP_DISCONNECT, .v1 = reason};
    snprintf(e.text, sizeof(e.text), "%s", (const char *)user);
    post(&e);
}


// --- Dial-up on IrCOMM. Once the call is up its bytes go to the PPP
// server, which hands its own back through pppserver_pump. ---

static uint32_t dial_now(void *user)
{
    return (uint32_t)(esp_timer_get_time() / 1000);
}

static void dial_ppp_start(void *user)
{
    pppserver_start();
}

static void dial_ppp_rx(void *user, const uint8_t *data, size_t n)
{
#if LOG_PPP_RX
    log_ev e = {.kind = EV_PPP_RX, .v1 = n, .n = n < sizeof(e.data) ? n : sizeof(e.data)};
    memcpy(e.data, data, e.n);
    post(&e);
#endif
    pppserver_rx(data, n);
}

static void dial_ppp_stop(void *user)
{
    pppserver_stop();
}

static void dial_event(void *user, dialup_event ev, int code, const char *text)
{
    log_ev e = {.kind = EV_DIALUP, .v1 = ev, .v2 = (uint32_t)code};
    snprintf(e.text, sizeof(e.text), "%s", text ? text : "");
    post(&e);
    if (ev == DIALUP_EV_OPEN) {
        uis_wake();
    } else if (ev == DIALUP_EV_PPP) {
        uis_event("Call up");
    } else if (ev == DIALUP_EV_DATA) {
        uis_event("BBS call up");
    } else if (ev == DIALUP_EV_HANGUP) {
        uis_event("Call ended");
    } else if (ev == DIALUP_EV_SYNC) {
        uis_wake();
        uis_sync(true);
        uis_event("%s sync with computer", text);
    } else if (ev == DIALUP_EV_SYNC_END) {
        uis_sync(false);
        uis_event("Sync ended");
    } else if (ev == DIALUP_EV_LOSSY_DROP) {
        uis_event_hold("Reconnect for a slower link");
    }
}

// --- Sync claims: an IrCOMM connection the computer has (docs/ir-host.md).
// Bytes and events go through hostlink's rings and queue; nothing blocks. ---

static void dial_sync_start(void *user, dialup_sync kind)
{
    const irlap_device *dev = last_seen.addr == ir.peer ? &last_seen : NULL;
    hostlink_sync_up(kind == DIALUP_SYNC_PALM ? IRH_KIND_PALM : IRH_KIND_CE, ir.peer,
                     dev ? dev->hints : NULL, dev ? dev->hint_len : 0, dev ? dev->nickname : "");
}

static void dial_sync_rx(void *user, const uint8_t *data, size_t n)
{
    hostlink_sync_rx(data, n);
}

static void dial_sync_stop(void *user, int reason)
{
    hostlink_sync_down((uint8_t)reason);
}

static bool dial_sync_full(void *user)
{
    return hostlink_sync_full();
}

static void dial_sync_lines(void *user, bool dtr, bool rts, uint32_t rate)
{
    hostlink_sync_line(irh_line_from_pda(dtr, rts), rate);
}

// A released claim closed IrCOMM; the link goes too after this long, unless
// some service (a new IrCOMM at the modem's AT stage, OBEX) uses it by then.
#define SYNC_LAP_DROP_MS 500
static bool sync_lap_drop;
static int64_t sync_lap_drop_at;

// Each turn of the irda task: the claim to dialup, the host's LINE and
// DATA to the PDA. Host DATA with no sync connection is thrown away.
static void sync_turn(bool call)
{
    hostlink_owner_t ho = hostlink_owner();
    dialup_sync claim = DIALUP_SYNC_NONE;
    if (ho.holder && ho.mode == IRH_MODE_PALM) {
        claim = DIALUP_SYNC_PALM;
    } else if (ho.holder && ho.mode == IRH_MODE_CE) {
        claim = DIALUP_SYNC_CE;
    }
    if (dialup_set_sync(&dial, claim, ho.gen)) {
        sync_lap_drop = true;
        sync_lap_drop_at = esp_timer_get_time() + SYNC_LAP_DROP_MS * 1000;
    }
    uint8_t lines;
    uint32_t rate;
    if (hostlink_host_line(&lines, &rate)) {
        dialup_sync_lines(&dial, lines & IRH_LINE_DTR, lines & IRH_LINE_RTS, rate);
    }
    const uint8_t *p;
    size_t k;
    while ((k = hostlink_down_peek(&p)) != 0) {
        if (dialup_syncing(&dial)) {
            k = dialup_send(&dial, p, k);
            if (!k) {
                break;
            }
        }
        hostlink_down_consume(k);
    }
    if (sync_lap_drop && esp_timer_get_time() >= sync_lap_drop_at) {
        sync_lap_drop = false;
        if (irlap_connected(&ir) && !irlmp_in_use(&lmp) && !beam_busy(&bm) && !call) {
            irlap_disconnect_request(&ir);
        }
    }
}

static const dialup_ops dial_ops = {
    .now_ms = dial_now,
    .ppp_start = dial_ppp_start,
    .ppp_rx = dial_ppp_rx,
    .ppp_stop = dial_ppp_stop,
    .event = dial_event,
    .dial = bbs_dial,
    .data_rx = bbs_rx,
    .data_stop = bbs_stop,
    .data_full = bbs_data_full,
    .sync_start = dial_sync_start,
    .sync_rx = dial_sync_rx,
    .sync_stop = dial_sync_stop,
    .sync_full = dial_sync_full,
    .sync_lines = dial_sync_lines,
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
    if (r == OBEX_WAIT) {
        return r;   // asked again shortly; logged once it's answered
    }
    log_ev e = {.kind = EV_PUT_BEGIN, .v1 = (uint32_t)r, .v2 = (uint32_t)length};
    snprintf(e.text, sizeof(e.text), "%s", name);
    post(&e);
    if (r == 0) {
        uis_receive_begin(name, length > 0 && length <= UINT32_MAX ? (uint32_t)length : 0);
        uis_wake();
    } else {
        uis_event("Refused %s", name);
    }
    return r;
}

static void obex_put_data(void *user, const uint8_t *data, size_t n)
{
    storage_put_data(data, n);
    uis_receive_bytes(n);
}

static void obex_put_end(void *user, bool ok)
{
    storage_put_end(ok);
    uis_receive_end();
}

static void obex_put_abandon(void *user)
{
    storage_put_abandon();
    uis_receive_end();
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
    .put_abandon = obex_put_abandon,
};

static bool obex_tp_connect(void *user, const uint8_t *data, size_t n, uint8_t *reply,
                            size_t *reply_len)
{
    tp_connect(user, data, n, reply, reply_len);
    obex_reset(&obex_srv);
    storage_put_abandon();
    uis_receive_end();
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
    storage_put_abandon();
    uis_receive_end();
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

// --- Sending a file: the beam driver on the irda task ---

enum { CMD_SEND, CMD_CANCEL, CMD_FORMAT, CMD_HANGUP, CMD_DISCOVER };

// CMD_SEND and CMD_FORMAT come holding the volume (storage_acquire), or for
// a send from the flash drive the drive (usbhost_acquire); the irda task
// releases it when it's done with the command.
typedef struct {
    uint8_t kind;
    uint32_t addr;          // 0 for the first device found
    uint32_t id;            // CMD_SEND, CMD_CANCEL, CMD_DISCOVER: the screen's id, 0 from the console
    uint32_t size;
    char path[CONTROL_PATH_MAX];
} send_cmd;

// The file under way. Reads happen on the irda task, one OBEX packet (at
// most OBEX_MAX_PACKET bytes) per reply from the PDA; a FAT read of that
// size from internal flash takes about a millisecond, which is short next
// to the IrLAP turnaround, and from a flash drive a few. A drive pulled
// mid-send fails the read and the send. No storage writes run meanwhile, since receiving
// needs the link we're using.
static FILE *send_fp;
static bool send_hold;      // the send's hold on the volume or the drive
static bool send_on_drive;  // ...the flash drive's
static uint32_t send_id;    // the send under way's id (send_cmd)
static long send_pos;
static uint32_t send_size;
static int64_t send_start_us, send_logged_us;
static char send_name[64];

// The OBEX Type for a file name. Palm's Exchange Manager routes .prc, .pdb
// and the rest by their extension, so those go with no Type.
static const char *type_for(const char *name)
{
    const char *dot = strrchr(name, '.');
    if (!dot) {
        return NULL;
    }
    if (strcasecmp(dot, ".vcf") == 0) {
        return "text/x-vCard";
    }
    if (strcasecmp(dot, ".vcs") == 0) {
        return "text/x-vCalendar";
    }
    if (strcasecmp(dot, ".txt") == 0) {
        return "text/plain";
    }
    return NULL;
}

// A path on the flash drive, else on Pollen's storage.
static bool path_on_drive(const char *path)
{
    return strncmp(path, USBHOST_BASE "/", sizeof(USBHOST_BASE)) == 0;
}

// Ends a command's hold on whichever side its path is on.
static void path_release(const char *path)
{
    if (path_on_drive(path)) {
        usbhost_release();
    } else {
        storage_release();
    }
}

static void send_error(const char *msg, const char *arg)
{
    log_ev e = {.kind = EV_SEND_ERROR};
    snprintf(e.text, sizeof(e.text), "%.40s%.80s", msg, arg);
    post(&e);
}

// A send that never started: logged, and short for the screen.
static void send_refused(uint32_t id, const char *msg, const char *arg, const char *screen)
{
    send_error(msg, arg);
    uis_beam_refused(id, screen);
    uis_event("Beam failed: %s", screen);
}

static long send_read(void *user, uint32_t off, uint8_t *buf, size_t n)
{
    if (!send_fp || (off != send_pos && fseek(send_fp, off, SEEK_SET) != 0)) {
        return OBEX_READ_ERROR;
    }
    size_t r = fread(buf, 1, n, send_fp);
    send_pos = off + r;
    if (r < n && ferror(send_fp)) {
        return OBEX_READ_ERROR;
    }
    return (long)r;
}

static void send_stage(void *user, beam_stage stage, const irlap_device *dev)
{
    log_ev e = {.kind = EV_SEND_STAGE, .v1 = stage, .v2 = dev->addr, .n = dev->hint_len};
    memcpy(e.data, dev->hints, dev->hint_len);
    memcpy(e.nick, dev->nickname, sizeof(e.nick));
    e.nick[sizeof(e.nick) - 1] = 0;
    post(&e);
    uis_beam_stage(stage);
}

// Logged once a second at most, and at the end. The screen gets every one.
static void send_progress(void *user, uint32_t done, uint32_t total)
{
    uis_beam_progress(done, total);
    int64_t t = esp_timer_get_time();
    if (done == total || t - send_logged_us >= 1000000) {
        send_logged_us = t;
        log_ev e = {.kind = EV_SEND_PROGRESS, .v1 = done, .v2 = total};
        post(&e);
    }
}

static void send_done(void *user, beam_result result, uint8_t code)
{
    if (send_fp) {
        fclose(send_fp);
        send_fp = NULL;
    }
    if (send_hold) {
        send_hold = false;
        if (send_on_drive) {
            usbhost_release();
        } else {
            storage_release();
        }
    }
    log_ev e = {.kind = EV_SEND_DONE, .v1 = result, .v2 = code, .v3 = send_size,
                .v4 = (uint32_t)((esp_timer_get_time() - send_start_us) / 1000)};
    snprintf(e.text, sizeof(e.text), "%s", send_name);
    post(&e);
    if (result == BEAM_OK) {
        uis_beam_done(true, "Sent");
        uis_event("Sent %s", send_name);
    } else {
        uis_beam_done(false, beam_result_text(result));
        uis_event("Beam failed: %s", beam_result_text(result));
    }
}

// The link lost too much at a high speed: beam starts over slower.
static void send_restart(void *user, uint32_t baud, uint32_t resent, uint32_t sent)
{
    log_ev e = {.kind = EV_SEND_RESTART, .v1 = baud, .v2 = resent, .v3 = sent};
    post(&e);
    uis_beam_restart();
}

static const beam_ops send_ops = {
    .read = send_read,
    .stage = send_stage,
    .progress = send_progress,
    .done = send_done,
    .restart = send_restart,
};

static void handle_cmd(const send_cmd *c)
{
    if (c->kind == CMD_FORMAT) {
        // Only with no file open on either side, or in the web pages.
        if (beam_busy(&bm) || irlap_connected(&ir)) {
            storage_release();
            send_error("format: busy, a send or a PDA link is under way", "");
            uis_event("Format: IR busy");
        } else if (!web_drive_lock()) {
            storage_release();
            send_error("format: busy, a web page is using the drive", "");
            uis_event("Format: web busy");
        } else {
            // storage_format marks the volume unavailable at once, so a page
            // that takes the drive after the unlock finds no storage.
            bool ok = storage_format();
            web_drive_unlock();
            if (!ok) {
                storage_release();
                send_error("format: couldn't start", "");
                uis_event("Format failed");
            }
        }
        return;
    }
    if (c->kind == CMD_HANGUP) {
        if (dial.phase == DIALUP_LOGIN || dial.phase == DIALUP_PPP || dial.phase == DIALUP_DATA) {
            dialup_hang_up(&dial);
        } else {
            send_error("no call to hang up", "");
        }
        return;
    }
    if (c->kind == CMD_DISCOVER) {
        // Only from NDM with nothing else under way; the result comes back
        // through uis_found.
        if (beam_busy(&bm) || irlap_connected(&ir)) {
            uis_found(c->id, NULL, 0, true);
        } else if (find_id) {
            // One is running: its result goes to the new id.
            find_id = c->id;
        } else {
            find_id = c->id;
            find_tries = 1;
            find_retry = false;
            irlap_discovery_request(&ir);
        }
        return;
    }
    if (c->kind == CMD_CANCEL) {
        // An id only cancels that send, not one started since.
        if (beam_busy(&bm) && (!c->id || c->id == send_id)) {
            beam_cancel(&bm);
        } else {
            send_error("nothing to cancel", "");
        }
        return;
    }
    // From here on the command's hold is released on every way out; a
    // started send keeps it until send_done.
    if (beam_busy(&bm)) {
        path_release(c->path);
        send_refused(c->id, "a send is already under way", "", "already sending");
        return;
    }
    if (find_id) {
        path_release(c->path);
        send_refused(c->id, "busy, looking for devices", "", "IR busy");
        return;
    }
    if (irlap_connected(&ir)) {
        path_release(c->path);
        send_refused(c->id, "busy, a PDA is connected", "", "a PDA is connected");
        return;
    }
    bool drive = path_on_drive(c->path);
    if (!drive && !storage_available()) {
        path_release(c->path);
        send_refused(c->id, "storage isn't available", "", "no storage");
        return;
    }
    send_fp = fopen(c->path, "rb");
    if (send_fp && drive) {
        // Reads straight into the packet, so no USB transfer is bigger.
        setvbuf(send_fp, NULL, _IONBF, 0);
    }
    if (!send_fp) {
        path_release(c->path);
        send_refused(c->id, "can't open ", c->path, "can't open the file");
        return;
    }
    const char *slash = strrchr(c->path, '/');
    const char *name = slash ? slash + 1 : c->path;
    if (obex_utf16_units(name) > OBEX_NAME_UNITS) {
        log_ev e = {.kind = EV_SEND_ERROR};
        snprintf(e.text, sizeof(e.text), "name cut to %d characters: %.80s", OBEX_NAME_UNITS, name);
        post(&e);
    }
    snprintf(send_name, sizeof(send_name), "%.63s", name);
    send_pos = 0;
    send_size = c->size;
    send_start_us = send_logged_us = esp_timer_get_time();
    // Before beam_start, which may report its first stage straight away.
    send_id = c->id;
    uis_beam_start(c->id, send_name, c->size);
    if (!beam_start(&bm, c->addr, name, type_for(name), c->size)) {
        fclose(send_fp);
        send_fp = NULL;
        path_release(c->path);
        send_error("busy, IrLAP isn't idle", "");
        uis_beam_done(false, "IR busy");
        uis_event("Beam failed: IR busy");
        return;
    }
    send_hold = true;
    send_on_drive = drive;
}

static void start_services(void)
{
    static const uint8_t lmp_support[3] = {0x01, 0x00, 0x00};   // IrLMP 1.1, no options
    irlmp_init(&lmp, &ir);
    ias_server_init(&ias, &lmp);
    ias.on_query = on_ias_query;
    ias_add_string(&ias, "Device", "DeviceName", "Pollen");
    ias_add_octets(&ias, "Device", "IrLMPSupport", lmp_support, sizeof(lmp_support));
    ias_add_integer(&ias, "OBEX", "IrDA:TinyTP:LsapSel", LSAP_OBEX);
    obex_init(&obex_srv, &obex_srv_ops, NULL);
    tinytp_init(&obex_tp, &lmp, LSAP_OBEX, &obex_tp_ops, (void *)"OBEX");
    if (!dialup_init(&dial, &lmp, &ias, LSAP_IRCOMM, LSAP_IRCOMM_RAW, &dial_ops, NULL)) {
        ESP_LOGE(TAG, "IrCOMM: no free LSAP or IAS room");
    }
    if (!beam_init(&bm, &ir, &lmp, &send_ops, NULL)) {
        ESP_LOGE(TAG, "no free LSAPs for sending");
    }
}

// Copy of ir.lossy for the console, under lossy_lock.
static irlap_lossy_entry lossy_copy[IRLAP_LOSSY_N];
static portMUX_TYPE lossy_lock = portMUX_INITIALIZER_UNLOCKED;

static void lossy_copy_update(void)
{
    taskENTER_CRITICAL(&lossy_lock);
    memcpy(lossy_copy, ir.lossy, sizeof(lossy_copy));
    taskEXIT_CRITICAL(&lossy_lock);
}

// A link went lossy above IRLAP_LOSSY_BAUD: later ones with peer go slower.
// An incoming dial-up that goes lossy early is hung up so the PDA redials.
static void on_lossy(void *user, uint32_t peer, uint32_t baud, uint32_t resent, uint32_t sent)
{
    lossy_copy_update();
    log_ev e = {.kind = EV_LOSSY, .v1 = peer, .v2 = baud, .v3 = resent, .v4 = sent};
    post(&e);
    if (baud) {
        dialup_link_lossy(&dial, sent);
    }
}

// A connection is capped by a list entry matched by nickname and hints.
static void on_lossy_name(void *user, uint32_t peer, const irlap_device *dev)
{
    lossy_copy_update();
    log_ev e = {.kind = EV_LOSSY_NAME, .v1 = peer};
    snprintf(e.nick, sizeof(e.nick), "%s", dev->nickname);
    post(&e);
}

static const irlap_ops ops = {
    .send = ir_send,
    .now_ms = ir_now_ms,
    .set_baud = ir_set_baud,
    .random = ir_random,
    .discovery_indication = on_discovery,
    .discovery_confirm = on_discovery_confirm,
    .connect_indication = on_connect_ind,
    .connect_confirm = on_connect,
    .data_indication = on_data,
    .disconnect_indication = on_disconnect,
    .reset_indication = on_reset,
    .lossy = on_lossy,
    .lossy_name_match = on_lossy_name,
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

static irlap_config lap_cfg;

// --- Raw mode (docs/ir-host.md): a computer has the IR port. IrLAP and
// everything above it stop, and raw_link (rawlink.c) passes the bytes. All on
// the irda task. ---

static raw_link raw;
// The UART's RX timeout in normal and raw mode, in byte times.
#define RX_TOUT 3

// RX events about every 2 ms of bytes, so RX pieces go out within 5 ms.
static uint32_t raw_rx_threshold(uint32_t baud)
{
    uint32_t n = baud / 5000;
    return n < 2 ? 2 : n;
}

static void raw_write(void *ctx, const uint8_t *d, size_t n)
{
    uart_write_bytes(IR_UART, d, n);
}

static bool raw_tx_idle(void *ctx)
{
    return uart_ll_is_tx_idle(UART_LL_GET_HW(IR_UART));
}

static void raw_set_baud(void *ctx, uint32_t baud)
{
    ir_set_baud(NULL, baud);
    uart_set_rx_full_threshold(IR_UART, raw_rx_threshold(baud));
}

static size_t raw_rx_flush(void *ctx)
{
    size_t n = 0;
    uart_get_buffered_data_len(IR_UART, &n);
    n += uart_ll_get_rxfifo_len(UART_LL_GET_HW(IR_UART));
    uart_flush_input(IR_UART);
    return n;
}

static void raw_send(void *ctx, const uint8_t *msg, size_t n)
{
    hostlink_raw_send(msg, n);
}

static const raw_io raw_ops = {
    .write = raw_write,
    .tx_idle = raw_tx_idle,
    .set_baud = raw_set_baud,
    .rx_flush = raw_rx_flush,
    .send = raw_send,
};

// On the irhost task: the host queued something, or the claim changed.
// UART_EVENT_MAX is no UART event, so it only wakes the irda task.
static void raw_wake(void)
{
    uart_event_t e = {.type = UART_EVENT_MAX};
    xQueueSend(uart_q, &e, 0);
}

// Pollen has a link (or one starting or closing), a send or a call, so a
// raw claim can't stop IrLAP.
static bool raw_busy(void)
{
    return irlap_connected(&ir) || ir.state == IRLAP_SETUP || ir.state == IRLAP_PCLOSE || beam_busy(&bm)
           || dial.phase == DIALUP_LOGIN || dial.phase == DIALUP_PPP || dial.phase == DIALUP_DATA;
}

// Takes the IR from IrLAP for claim gen: its last frame goes, then 9600.
// raw_check made sure no link, send or call is up, so nothing breaks.
static void raw_begin(uint16_t gen)
{
    if (find_id) {
        uis_found(find_id, NULL, 0, true);
        find_id = 0;
    }
    find_retry = false;
    uart_wait_tx_done(IR_UART, pdMS_TO_TICKS(500));
    if (cur_baud != 9600) {
        ir_set_baud(NULL, 9600);
    }
    uart_set_rx_full_threshold(IR_UART, raw_rx_threshold(9600));
    uart_enable_intr_mask(IR_UART, UART_INTR_FRAM_ERR);
    uart_flush_input(IR_UART);
    raw_start(&raw, &raw_ops, hostlink_raw_queue(), gen, 9600);
    ESP_LOGI(TAG, "raw mode: IrLAP stopped, the computer has the IR");
}

// The claim has gone: TX still in the UART leaves (at most RAW_AHEAD_US or
// 64 bytes), then IrLAP and the services start afresh at 9600.
static void raw_end(void)
{
    raw_stop(&raw);
    uart_wait_tx_done(IR_UART, pdMS_TO_TICKS(500));
    uart_disable_intr_mask(IR_UART, UART_INTR_FRAM_ERR);
    uart_set_rx_full_threshold(IR_UART, IRLAP_RX_CHUNK);
    if (cur_baud != 9600) {
        ir_set_baud(NULL, 9600);
    }
    uart_flush_input(IR_UART);
    irlap_lossy_entry lossy[IRLAP_LOSSY_N];   // the lossy list outlasts raw mode
    memcpy(lossy, ir.lossy, sizeof(lossy));
    uint8_t lossy_next = ir.lossy_next;
    irlap_init(&ir, &lap_cfg, &ops, NULL);
    memcpy(ir.lossy, lossy, sizeof(lossy));
    ir.lossy_next = lossy_next;
    lossy_copy_update();
    start_services();
#if LOG_FRAMES
    sir_decoder_init(&rx_log_dec);
    sir_decoder_init(&tx_log_dec);
#endif
    ESP_LOGI(TAG, "raw mode over, IrLAP listening at 9600");
}

// Starts or stops raw mode as raw claims come and go. True while it's on.
static bool raw_check(void)
{
    hostlink_owner_t ho = hostlink_owner();
    raw_queue *q = hostlink_raw_queue();
    bool want = q && ho.holder && ho.mode == IRH_MODE_RAW;
    if (raw.on && (!want || ho.gen != raw.gen)) {
        raw_end();
    }
    // The claim was granted on the irhost task; a PDA may have linked since.
    // Then Pollen keeps the IR and takes the claim back (RELEASED 3).
    static bool refused;
    static uint16_t refused_gen;
    if (want && !raw.on && !(refused && refused_gen == ho.gen)) {
        if (raw_busy()) {
            refused = true;
            refused_gen = ho.gen;
            hostlink_take_back(ho.gen);
            ESP_LOGW(TAG, "raw claim taken back, Pollen has a link, send or call up");
        } else {
            raw_begin(ho.gen);
        }
    }
    if (!raw.on && q) {
        rawq_drain(q);
    }
    return raw.on;
}

// A UART event in raw mode. Bytes are timed from when the event came: the
// last one ended then, or RX_TOUT byte times before on a timeout.
static void raw_uart_event(const uart_event_t *ev)
{
    static uint8_t b[256];
    uint32_t bt = raw_byte_us(raw.baud);
    int64_t t = esp_timer_get_time();
    size_t left = 0;
    uint8_t errs = 0;
    switch (ev->type) {
    case UART_DATA:
        left = ev->size;
        if (ev->timeout_flag) {
            t -= RX_TOUT * bt;
        }
        break;
    case UART_FRAME_ERR:
    case UART_PARITY_ERR:
    case UART_BREAK:
        errs = RAW_RX_FRAMING;
        break;
    case UART_FIFO_OVF:
    case UART_BUFFER_FULL:
        // Bytes were lost; read all there is.
        errs = RAW_RX_OVERFLOW;
        uart_get_buffered_data_len(IR_UART, &left);
        break;
    default:
        // TX queued or the claim changed: raw_step looks.
        return;
    }
    if (errs) {
        raw_rx(&raw, NULL, 0, (uint64_t)t, errs);
    }
    while (left) {
        int n = uart_read_bytes(IR_UART, b, left < sizeof(b) ? left : sizeof(b), 0);
        if (n <= 0) {
            break;
        }
        left -= (size_t)n;
        raw_rx(&raw, b, (size_t)n, (uint64_t)t - (uint64_t)left * bt, 0);
    }
}

// Runs raw_step until it wants to wait, and returns how many ticks to wait
// on the UART queue. A TX_DONE or the end of a mute that's under 2 ms away
// is waited for here, so its time is right to a few microseconds; a host
// write meanwhile cuts the wait short.
static TickType_t raw_turn(void)
{
    raw_queue *q = hostlink_raw_queue();
    for (int i = 0; i < 64; i++) {
        uint64_t now = (uint64_t)esp_timer_get_time();
        raw_wait w = raw_step(&raw, now);
        if (w.at <= now) {
            continue;
        }
        if (w.precise && w.at - now <= 2000) {
            size_t used = bytering_used(&q->ring);
            while ((uint64_t)esp_timer_get_time() < w.at && bytering_used(&q->ring) == used) {
                esp_rom_delay_us(2);
            }
            continue;
        }
        uint64_t until = w.precise ? w.at - 1500 : w.at;
        uint64_t ms = (until - now + 999) / 1000;
        return pdMS_TO_TICKS(ms < 1 ? 1 : ms > 100 ? 100 : ms);
    }
    return 1;
}

// Console and screen commands while the computer has the IR: no sends.
static void raw_cmd(void)
{
    send_cmd c;
    if (!xQueueReceive(cmd_q, &c, 0)) {
        return;
    }
    if (c.kind == CMD_DISCOVER) {
        uis_found(c.id, NULL, 0, true);
    } else if (c.kind == CMD_SEND) {
        path_release(c.path);
        send_refused(c.id, "busy, a computer has the IR", "", "computer has IR");
    } else {
        handle_cmd(&c);
    }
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
    lap_cfg = (irlap_config){
        .addr = device_addr(),
        // Hint byte 1: computer, with the extension bit. Byte 2: IrCOMM and OBEX.
        .hints = {0x84, 0x24},
        .hint_len = 2,
        .nickname = "Pollen",
        .baud_mask = ir_speed_mask(ir_speed_cap),
        .min_turn_us = 1000,
    };
    irlap_init(&ir, &lap_cfg, &ops, NULL);
    start_services();
#if LOG_FRAMES
    sir_decoder_init(&rx_log_dec);
    sir_decoder_init(&tx_log_dec);
#endif
    ESP_LOGI(TAG, "IrLAP secondary up, address %08lx, nickname \"%s\"",
             (unsigned long)irlap_addr(&ir), lap_cfg.nickname);

    static uint8_t buf[1024];
    uint32_t stats_good = 0, stats_bad = 0, stats_i = 0, stats_early = 0, stats_f = 0;
    int64_t stats_at = esp_timer_get_time(), frames_at = stats_at;
    bool call_shown = false;
    uart_event_t ev;
    TickType_t raw_ticks = 1;
    for (;;) {
        if (xQueueReceive(uart_q, &ev, raw.on ? raw_ticks : pdMS_TO_TICKS(POLL_MS))) {
            if (raw.on) {
                do {
                    raw_uart_event(&ev);
                } while (xQueueReceive(uart_q, &ev, 0));
            } else switch (ev.type) {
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
        // Raw mode leaves IrLAP and the services alone until the claim ends.
        if (raw_check()) {
            raw_ticks = raw_turn();
            raw_cmd();
            continue;
        }
        send_cmd cmd;
        if (xQueueReceive(cmd_q, &cmd, 0)) {
            handle_cmd(&cmd);
        }
        if (find_retry) {
            find_retry = false;
            if (irlap_connected(&ir) || beam_busy(&bm)) {
                uis_found(find_id, NULL, 0, true);
                find_id = 0;
            } else {
                find_tries++;
                irlap_discovery_request(&ir);
            }
        }
        // irspeed changes take effect from the next connection.
        uint8_t speeds = ir_speed_mask(ir_speed_cap);
        if (ir.cfg.baud_mask != speeds) {
            ir.cfg.baud_mask = speeds;
            lap_cfg.baud_mask = speeds;
        }
        irlap_poll(&ir);
        bool call = dial.phase == DIALUP_LOGIN || dial.phase == DIALUP_PPP
            || dial.phase == DIALUP_DATA;
        // lwIP's and the computer's output into the line before IrLMP pulls
        // from it.
        pppserver_pump(&dial);
        bbs_pump(&dial);
        sync_turn(call);
        irlmp_poll(&lmp);
        dialup_poll(&dial);
        call = dial.phase == DIALUP_LOGIN || dial.phase == DIALUP_PPP
            || dial.phase == DIALUP_DATA;
        if (call != call_shown) {
            call_shown = call;
            uis_call(call);
        }
        beam_poll(&bm);

        // Decoder counts to the screen every second, to the log every 10 s
        // when they change.
        int64_t t = esp_timer_get_time();
        if (t - frames_at > 1000000) {
            frames_at = t;
            uis_frames(ir.dec.good, ir.dec.bad_fcs, ir.dec.overrun, ir.dec.aborted);
        }
        if (t - stats_at > 10000000) {
            stats_at = t;
            if (ir.dec.good != stats_good || ir.dec.bad_fcs != stats_bad) {
                stats_good = ir.dec.good;
                stats_bad = ir.dec.bad_fcs;
                log_ev e = {.kind = EV_STATS, .v1 = ir.dec.good, .v2 = ir.dec.bad_fcs,
                            .v3 = ir.dec.overrun, .v4 = ir.dec.aborted};
                post(&e);
            }
            if (ir.i_sent != stats_i || ir.early_repolls != stats_early || ir.f_expiries != stats_f) {
                stats_i = ir.i_sent;
                stats_early = ir.early_repolls;
                stats_f = ir.f_expiries;
                log_ev e = {.kind = EV_LAP_STATS, .v1 = ir.i_sent, .v2 = ir.early_repolls,
                            .v3 = ir.f_expiries, .v4 = ir.early_backoffs};
                uint32_t more[3] = {ir.i_resent, ir.i_resent_dup, ir.stale_replies};
                memcpy(e.data, more, sizeof(more));
                e.n = sizeof(more);
                post(&e);
            }
        }
    }
}

// --- Serial console on UART0, the log port ---
// One command a line, ended by CR or LF:
//   ls                  inbox/ and outbox/ with sizes
//   send PATH [ADDR]    send /data/PATH (spaces allowed), to the device at
//                       ADDR (8 hex digits) if given
//   cancel              stop the send under way
//   format yes          format the storage partition, erasing it
//   usb                 who has the volume, and whether a computer is attached
//   wifi                Wi-Fi state; wifi SSID PASSWORD joins a network and
//                       saves it, with quotes around words that have spaces
//                       ("My Net") and "" for no password; wifi off forgets
//   tz [TZ]             time zone, a POSIX TZ string, e.g. EST5EDT,M3.2.0,M11.1.0
//   net                 PPP and BBS state and counts
//   phone               the phone book; phone add NUMBER HOST[:PORT] [raw]
//                       NAME, phone del NUMBER, phone strict on|off
// Directory listings and stat run here; the irda task does the rest. Each
// command that uses /data first takes the volume back from the USB host.

static bool take_volume(const char *cmd)
{
    if (!storage_owned()) {
        printf("%s: waiting for the computer to let go of the drive\n", cmd);
    }
    if (!storage_acquire_wait(CONTROL_TAKE_MS)) {
        printf("%s: couldn't get the drive back from the computer\n", cmd);
        return false;
    }
    return true;
}

static void list_dir(const char *dir)
{
    DIR *d = opendir(dir);
    if (!d) {
        printf("%s: can't open\n", dir);
        return;
    }
    printf("%s/\n", dir + sizeof(STORAGE_BASE));
    int n = 0;
    struct dirent *de;
    char path[300];
    while ((de = readdir(d))) {
        struct stat st;
        snprintf(path, sizeof(path), "%s/%s", dir, de->d_name);
        if (stat(path, &st) == 0 && S_ISREG(st.st_mode)) {
            printf("  %8ld  %s\n", (long)st.st_size, de->d_name);
        } else {
            printf("  %8s  %s/\n", "", de->d_name);
        }
        n++;
    }
    closedir(d);
    if (!n) {
        printf("  (empty)\n");
    }
}

static bool is_addr(const char *s)
{
    if (strlen(s) != 8) {
        return false;
    }
    for (int i = 0; i < 8; i++) {
        if (!isxdigit((unsigned char)s[i])) {
            return false;
        }
    }
    return true;
}

// Takes the volume (or the flash drive, for a path under /usb), checks the
// file and queues the send, which keeps the hold until the irda task is
// done with it.
static control_result queue_send(const char *path, uint32_t addr, uint32_t id, uint32_t *size)
{
    send_cmd c = {.kind = CMD_SEND, .addr = addr, .id = id};
    if (snprintf(c.path, sizeof(c.path), "%s", path) >= (int)sizeof(c.path)) {
        return CONTROL_NO_FILE;
    }
    if (path_on_drive(c.path)) {
        if (!usbhost_acquire()) {
            return CONTROL_NO_FLASH;
        }
    } else {
        if (!storage_acquire_wait(CONTROL_TAKE_MS)) {
            return CONTROL_NO_DRIVE;
        }
        if (!storage_available()) {
            storage_release();
            return CONTROL_NO_STORAGE;
        }
    }
    struct stat st;
    if (stat(c.path, &st) != 0 || !S_ISREG(st.st_mode)) {
        path_release(c.path);
        return CONTROL_NO_FILE;
    }
    c.size = (uint32_t)st.st_size;
    *size = c.size;
    if (!c.size) {
        path_release(c.path);
        return CONTROL_EMPTY;
    }
    xQueueSend(cmd_q, &c, portMAX_DELAY);
    return CONTROL_OK;
}

// Ids for the screen's sends and discoveries. Only the UI task asks, so a
// plain counter will do. Never 0.
static uint32_t screen_id(void)
{
    static uint32_t next_id;
    if (++next_id == 0) {
        next_id = 1;
    }
    return next_id;
}

control_result control_send(const char *path, uint32_t addr, uint32_t *id)
{
    *id = screen_id();
    uint32_t size;
    return queue_send(path, addr, *id, &size);
}

void control_discover(uint32_t *id)
{
    *id = screen_id();
    send_cmd c = {.kind = CMD_DISCOVER, .id = *id};
    xQueueSend(cmd_q, &c, portMAX_DELAY);
}

void control_cancel(uint32_t id)
{
    send_cmd c = {.kind = CMD_CANCEL, .id = id};
    xQueueSend(cmd_q, &c, portMAX_DELAY);
}

void control_hang_up(void)
{
    send_cmd c = {.kind = CMD_HANGUP};
    xQueueSend(cmd_q, &c, portMAX_DELAY);
}

control_result control_format(void)
{
    if (!storage_acquire_wait(CONTROL_TAKE_MS)) {
        return CONTROL_NO_DRIVE;
    }
    send_cmd c = {.kind = CMD_FORMAT};
    xQueueSend(cmd_q, &c, portMAX_DELAY);
    return CONTROL_OK;
}

// The path is the rest of the line, spaces and all; a last word of exactly
// 8 hex digits is the device address instead.
static void cmd_send(char *args)
{
    char *path = args + strspn(args, " \t");
    size_t len = strlen(path);
    while (len && (path[len - 1] == ' ' || path[len - 1] == '\t')) {
        path[--len] = 0;
    }
    uint32_t addr = 0;
    char *last = strrchr(path, ' ');
    char *tab = strrchr(path, '\t');
    if (tab > last) {
        last = tab;
    }
    if (last && is_addr(last + 1)) {
        addr = strtoul(last + 1, NULL, 16);
        while (last > path && (last[-1] == ' ' || last[-1] == '\t')) {
            last--;
        }
        *last = 0;
    }
    if (!*path) {
        printf("usage: send PATH [ADDR], e.g. send inbox/Memo.txt\n");
        return;
    }
    // Paths are under /data, given with or without it, or on the flash
    // drive under /usb.
    bool on_usb = false;
    if (strncmp(path, STORAGE_BASE "/", sizeof(STORAGE_BASE)) == 0) {
        path += sizeof(STORAGE_BASE);
    } else if (strncmp(path, USBHOST_BASE "/", sizeof(USBHOST_BASE)) == 0) {
        path += sizeof(USBHOST_BASE);
        on_usb = true;
    }
    const char *base = on_usb ? USBHOST_BASE : STORAGE_BASE;
    while (*path == '/') {
        path++;
    }
    if (!fat_path_ok(path)) {
        printf("send: stay under %s or %s\n", STORAGE_BASE, USBHOST_BASE);
        return;
    }
    char full[160];
    snprintf(full, sizeof(full), "%s/%s", base, path);
    if (!on_usb && !storage_owned()) {
        printf("send: waiting for the computer to let go of the drive\n");
    }
    uint32_t size = 0;
    switch (queue_send(full, addr, 0, &size)) {
    case CONTROL_OK:
        printf("send: %s, %lu bytes\n", full, (unsigned long)size);
        break;
    case CONTROL_NO_DRIVE:
        printf("send: couldn't get the drive back from the computer\n");
        break;
    case CONTROL_NO_STORAGE:
        printf("send: storage isn't available\n");
        break;
    case CONTROL_NO_FILE:
        printf("send: no file %s\n", full);
        break;
    case CONTROL_NO_FLASH:
        printf("send: no flash drive mounted\n");
        break;
    case CONTROL_EMPTY:
        printf("send: %s is empty, not sent\n", full);
        break;
    }
}

// wifi, wifi off, or wifi SSID PASSWORD with "" around words with spaces.
static void cmd_wifi(char *args)
{
    char *argv[2];
    bool quoted[2];
    int n = cmdargs_split(args, argv, quoted, 2);
    if (n == 0) {
        wifi_print();
    } else if (n == 1 && !quoted[0] && strcmp(argv[0], "off") == 0) {
        wifi_forget();
        printf("wifi: network forgotten\n");
    } else if (n != 2) {
        printf("usage: wifi SSID PASSWORD, e.g. wifi \"My Net\" secret123, or wifi Cafe \"\" "
               "for no password; wifi off forgets\n");
    } else if (!wifi_set(argv[0], argv[1])) {
        printf("wifi: the SSID takes 1 to %d bytes, the password 8 to %d characters, "
               "64 hex digits, or none\n", WIFI_SSID_MAX, WIFI_PASS_MAX - 1);
    } else {
        printf("wifi: saved \"%s\", joining\n", argv[0]);
    }
}

static void cmd_tz(char *args)
{
    char *argv[1];
    int n = cmdargs_split(args, argv, NULL, 1);
    if (n == 1 && !tz_set(argv[0])) {
        printf("tz: a POSIX TZ string with no spaces, e.g. UTC0 or EST5EDT,M3.2.0,M11.1.0\n");
        return;
    }
    if (n < 0) {
        printf("usage: tz [TZ]\n");
        return;
    }
    time_t now = time(NULL);
    struct tm tm;
    localtime_r(&now, &tm);
    char buf[40];
    strftime(buf, sizeof(buf), "%Y-%m-%d %H:%M:%S %Z", &tm);
    printf("tz: %s, local time %s%s\n", tz_get(), buf, tm.tm_year < 120 ? " (not set yet)" : "");
}

static void cmd_net(void)
{
    pppserver_state st;
    pppserver_status(&st);
    char peer[16] = "none";
    if (st.peer_ip) {
        ip4_addr_t a = {.addr = st.peer_ip};
        ip4addr_ntoa_r(&a, peer, sizeof(peer));
    }
    char ours[16];
    ip4_addr_t o = {.addr = st.server_ip};
    ip4addr_ntoa_r(&o, ours, sizeof(ours));
    printf("net: PPP %s%s, PDA %s, Pollen %s, NAPT %s, Wi-Fi %s\n", st.phase,
           st.line ? ", call up" : "", peer, ours, st.napt ? "on" : "off",
           wifi_connected() ? "up" : "down");
    printf("net: this call in %lu bytes, out %lu bytes; ring drops %lu, rx drops %lu, %lu calls\n",
           (unsigned long)st.bytes_in, (unsigned long)st.bytes_out, (unsigned long)st.ring_drops,
           (unsigned long)st.rx_drops, (unsigned long)st.calls);
    bbs_state bs;
    bbs_status(&bs);
    printf("net: BBS %s%s, in %lu bytes, out %lu bytes; drops %lu, %lu calls\n",
           bs.connected ? "up, " : "none", bs.name, (unsigned long)bs.bytes_in,
           (unsigned long)bs.bytes_out, (unsigned long)bs.drops, (unsigned long)bs.calls);
    printf("net: free heap %u bytes internal (lowest %u), %u PSRAM\n",
           (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
           (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL),
           (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
}

static void phone_usage(void)
{
    printf("usage: phone, phone add NUMBER HOST[:PORT] [raw] NAME, phone del NUMBER, "
           "phone strict on|off\n");
}

static void phone_list(void)
{
    phonebook *pb = heap_caps_malloc(sizeof(phonebook), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!pb) {
        printf("phone: out of memory\n");
        return;
    }
    // Holding the drive, so the copy is the file as it is now.
    phonefile_cached(pb);
    if (!storage_available()) {
        printf("phone: storage isn't available\n");
    } else {
        printf("phone: %d entr%s, strict %s, in %s\n", pb->count, pb->count == 1 ? "y" : "ies",
               pb->strict ? "on" : "off", PHONEBOOK_PATH);
    }
    for (int i = 0; i < pb->count; i++) {
        char line[PHONEBOOK_NUMBER + PHONEBOOK_HOST + PHONEBOOK_NAME + 16];
        phonebook_format(&pb->e[i], line, sizeof(line));
        printf("  %s\n", line);
    }
    heap_caps_free(pb);
}

static void cmd_phone(char *args)
{
    args += strspn(args, " \t");
    char *rest = args + strcspn(args, " \t");
    if (*rest) {
        *rest++ = 0;
        rest += strspn(rest, " \t");
    }
    if (!take_volume("phone")) {
        return;
    }
    // The first use writes the example if there's no file.
    if (storage_available()) {
        phonefile_example();
    }
    phonefile_result r = PHONEFILE_OK;
    int removed = 0;
    if (!*args) {
        phone_list();
    } else if (strcmp(args, "add") == 0) {
        phonebook_entry e;
        if (!phonebook_parse_line(rest, strlen(rest), &e)) {
            phone_usage();
        } else {
            char line[PHONEBOOK_NUMBER + PHONEBOOK_HOST + PHONEBOOK_NAME + 16];
            phonebook_format(&e, line, sizeof(line));
            r = phonefile_change(e.number, line, -1, &removed);
            if (r == PHONEFILE_OK) {
                printf("phone: %s %s\n", removed ? "replaced" : "added", line);
            }
        }
    } else if (strcmp(args, "del") == 0 && *rest) {
        r = phonefile_change(rest, NULL, -1, &removed);
        if (r == PHONEFILE_OK) {
            printf(removed ? "phone: deleted %s\n" : "phone: no entry for %s\n", rest);
        }
    } else if (strcmp(args, "strict") == 0 && (strcmp(rest, "on") == 0 || strcmp(rest, "off") == 0)) {
        r = phonefile_change(NULL, NULL, strcmp(rest, "on") == 0, NULL);
        if (r == PHONEFILE_OK) {
            printf("phone: strict %s\n", rest);
        }
    } else {
        phone_usage();
    }
    if (r != PHONEFILE_OK) {
        printf("phone: %s\n", phonefile_error(r));
    }
    storage_release();
}

// webpass shows whether it's set, webpass off clears it, anything else
// (spaces kept) is the new password.
static void cmd_webpass(char *args)
{
    args += strspn(args, " \t");
    size_t n = strlen(args);
    while (n && (args[n - 1] == ' ' || args[n - 1] == '\t')) {
        args[--n] = 0;
    }
    if (!n) {
        printf("webpass: %s\n", web_pass_is_set() ? "set" : "not set, the web pages can't be used over Wi-Fi");
    } else if (strcmp(args, "off") == 0) {
        printf(web_pass_set(NULL) ? "webpass: off\n" : "webpass: couldn't save\n");
    } else if (!web_pass_valid(args)) {
        printf("webpass: %d to %d characters, letters, digits, spaces or symbols\n", WEB_PASS_MIN, WEB_PASS_MAX);
    } else {
        printf(web_pass_set(args) ? "webpass: set\n" : "webpass: couldn't save\n");
    }
    memset(args, 0, n);
}

static void cmd_usb(void)
{
    if (usbhost_mode() == USB_MODE_DRIVE) {
        static const char *const what[] = {
            [USBHOST_OFF] = "off",
            [USBHOST_NONE] = "no drive",
            [USBHOST_MOUNTING] = "mounting",
            [USBHOST_MOUNTED] = "mounted at " USBHOST_BASE,
            [USBHOST_UNREADABLE] = "a drive with no FAT32 or exFAT volume",
        };
        printf("usb: Flash drive mode, %s", what[usbhost_get_state()]);
        if (usbhost_mounted() && usbhost_free_kb() != UINT32_MAX) {
            printf(", %lu KB free of %lu KB", (unsigned long)usbhost_free_kb(),
                   (unsigned long)usbhost_total_kb());
        }
        printf("; beams saved to %s\n", save_to_name(usbhost_save_to()));
        return;
    }
    storage_state st;
    storage_status(&st);
    printf("usb: Computer mode, computer %s, drive %s%s, %d hold(s)\n",
           st.host ? "attached" : "not attached",
           st.host_has ? "with the computer" : st.owned ? "with Pollen" : "changing hands",
           st.owned && !st.available ? " (not mounted)" : "", st.users);
}

// irhost key [new]: the IR key and certificate fingerprint for the link on
// Wi-Fi, or a new key.
static void cmd_irhost_key(bool renew)
{
    if (renew && !irtcp_key_new()) {
        printf("irhost: no IR key yet, turn it on with irhost wifi on\n");
        return;
    }
    if (renew) {
        // The key task saves it; wait for it so the new one is printed.
        for (int i = 0; i < 50; i++) {
            irtcp_state ts;
            irtcp_status(&ts);
            if (!ts.making) {
                break;
            }
            vTaskDelay(pdMS_TO_TICKS(20));
        }
    }
    char key[IRK_KEY_LEN + 1], fp[IRK_FP_TEXT];
    if (!irtcp_key(key) || !irtcp_fingerprint(fp)) {
        irtcp_state ts;
        irtcp_status(&ts);
        printf("irhost: %s\n", ts.making ? "making the key, try again in a moment"
                                         : "no IR key yet, turn it on with irhost wifi on");
        return;
    }
    printf("irhost: IR key %s\nirhost: SHA-256 %s\n", key, fp);
    memset(key, 0, sizeof(key));
}

// irhost wifi on|off, irhost key [new], irhost: the IR host link's port,
// sessions, who has the IR and counts.
static void cmd_irhost(char *args)
{
    char *argv[3];
    int n = cmdargs_split(args, argv, NULL, 3);
    if (n == 2 && strcmp(argv[0], "wifi") == 0 && (!strcmp(argv[1], "on") || !strcmp(argv[1], "off"))) {
        if (!irtcp_set(strcmp(argv[1], "on") == 0)) {
            printf("irhost: couldn't save it\n");
        }
    } else if (n >= 1 && strcmp(argv[0], "key") == 0 && (n == 1 || (n == 2 && !strcmp(argv[1], "new")))) {
        cmd_irhost_key(n == 2);
        return;
    } else if (n != 0) {
        printf("usage: irhost, irhost wifi on|off, irhost key [new]\n");
        return;
    }
    hostlink_status_t st;
    hostlink_status(&st);
    irtcp_state ts;
    irtcp_status(&ts);
    if (!st.started) {
        printf("irhost: didn't start\n");
        return;
    }
    if (st.usb_port) {
        printf("irhost: USB port %s, %s; ", st.port_open ? "open" : "closed",
               !st.port_open ? "no session" : st.hello ? "session up" : "waiting for HELLO");
    } else {
        printf("irhost: no USB port%s; ", usbhost_mode() == USB_MODE_DRIVE ? " in Flash drive mode" : "");
    }
    printf("IR with %s", st.owner.holder == IRH_HOLDER_USB ? "the USB host"
                         : st.owner.holder == IRH_HOLDER_TCP ? "a network host" : "Pollen");
    if (st.owner.holder) {
        printf(" (%s)", irh_mode_name(st.owner.mode));
    }
    printf("\nirhost: %lu messages in, %lu out, %lu errors, %lu bytes skipped, %lu claims,"
           " %lu refused, %lu timeouts, %lu bytes not sent\n",
           (unsigned long)st.n.msgs_in, (unsigned long)st.n.msgs_out, (unsigned long)st.n.errs,
           (unsigned long)st.n.skipped, (unsigned long)st.n.claims, (unsigned long)st.n.refused,
           (unsigned long)st.n.timeouts, (unsigned long)st.write_drops);
    char ip[16] = "";
    if (ts.connected) {
        ip4_addr_t a = {.addr = ts.peer};
        ip4addr_ntoa_r(&a, ip, sizeof(ip));
    }
    printf("irhost: Wi-Fi %s, port %d, %s; %lu sessions, %lu refused (busy), %lu failed, %lu locked out\n",
           !ts.on ? "off" : ts.making ? "on, making the key" : !ts.ready ? "on, no key"
           : ts.listening ? "on" : "on, waiting for Wi-Fi",
           IRTCP_PORT, ts.connected ? (st.tcp_hello ? "session up" : "waiting for HELLO") : "no session",
           (unsigned long)ts.sessions, (unsigned long)ts.refused, (unsigned long)ts.failed,
           (unsigned long)ts.locked);
    if (ts.connected) {
        printf("irhost: Wi-Fi host %s, %lu messages in, %lu out, %lu errors, %lu claims, %lu bytes not sent\n",
               ip, (unsigned long)st.tcp_n.msgs_in, (unsigned long)st.tcp_n.msgs_out,
               (unsigned long)st.tcp_n.errs, (unsigned long)st.tcp_n.claims,
               (unsigned long)st.tcp_write_drops);
    }
    printf("irhost: sync %s, %lu links, %lu bytes to the PDA, %lu from it, %lu waiting,"
           " %lu lost\n",
           st.link_up ? (st.link_kind == IRH_KIND_PALM ? "link up (Palm)" : "link up (CE)")
           : "no link",
           (unsigned long)st.n.links, (unsigned long)st.n.data_in, (unsigned long)st.n.data_out,
           (unsigned long)st.up_waiting, (unsigned long)st.lost);
    // Counts read from the irda task's copy; good enough for a look.
    const raw_counts *rn = &raw.n;
    printf("irhost: raw %s at %lu, TX %lu bytes in %lu bursts (%lu bad baud, %lu cut, %lu full,"
           " %lu bytes dropped), %lu queued\n",
           raw.on ? "on" : "off", (unsigned long)raw.baud, (unsigned long)rn->tx_bytes,
           (unsigned long)rn->tx_bursts, (unsigned long)rn->bad_baud, (unsigned long)rn->cut,
           (unsigned long)rn->full, (unsigned long)rn->dropped, (unsigned long)st.raw_queued);
    printf("irhost: raw RX %lu bytes in %lu bursts, %lu pieces, %lu echo, %lu framing,"
           " %lu overflow, %lu lost\n",
           (unsigned long)rn->rx_bytes, (unsigned long)rn->rx_bursts, (unsigned long)rn->rx_pieces,
           (unsigned long)rn->echo, (unsigned long)rn->framing, (unsigned long)rn->overflow,
           (unsigned long)st.raw_lost);
}

// usbmode computer|drive: saved, used from the next restart.
static void cmd_usbmode(char *args)
{
    char *arg = args + strspn(args, " \t");
    arg[strcspn(arg, " \t")] = 0;
    if (!*arg) {
        printf("usbmode: %s (computer or drive; a change takes a restart)\n",
               usb_mode_name(usbhost_mode()));
        return;
    }
    usb_mode m;
    if (!usb_mode_parse(arg, &m)) {
        printf("usage: usbmode computer|drive\n");
        return;
    }
    if (!usbhost_mode_save(m)) {
        printf("usbmode: couldn't save it\n");
        return;
    }
    printf("usbmode: %s from the next restart\n", usb_mode_name(m));
}

// irspeed [9600|19200|38400|57600|115200]: the fastest IR speed offered,
// saved, used from the next connection.
static void cmd_irspeed(char *args)
{
    char *arg = args + strspn(args, " \t");
    arg[strcspn(arg, " \t")] = 0;
    if (!*arg) {
        printf("irspeed: %lu bps\n", (unsigned long)ir_speed_cap);
        irlap_lossy_entry lossy[IRLAP_LOSSY_N];
        taskENTER_CRITICAL(&lossy_lock);
        memcpy(lossy, lossy_copy, sizeof(lossy));
        taskEXIT_CRITICAL(&lossy_lock);
        bool any = false;
        uint32_t t = ir_now_ms(NULL);
        for (int i = 0; i < IRLAP_LOSSY_N; i++) {
            if (lossy[i].dev.addr && t - lossy[i].seen_ms <= IRLAP_LOSSY_MS) {
                if (!any) {
                    printf("lossy, 57600 at most until 30 min after its last connection:\n");
                }
                printf("  %08lx \"%s\"\n", (unsigned long)lossy[i].dev.addr, lossy[i].dev.nickname);
                any = true;
            }
        }
        return;
    }
    char *end;
    unsigned long b = strtoul(arg, &end, 10);
    if (*end || !ir_speed_valid((uint32_t)b)) {
        printf("usage: irspeed 9600|19200|38400|57600|115200\n");
        return;
    }
    if (!ir_speed_save((uint32_t)b)) {
        printf("irspeed: couldn't save it\n");
        return;
    }
    printf("irspeed: %lu bps from the next connection\n", b);
}

// tls [on|off], tls plain [on|off]: the TLS offload for pMail and plain
// TLS1 on 4443 with devices paired, saved to NVS.
static void cmd_tls(char *args)
{
    char *argv[3];
    int n = cmdargs_split(args, argv, NULL, 3);
    bool plain = n >= 1 && strcmp(argv[0], "plain") == 0;
    const char *v = plain ? (n >= 2 ? argv[1] : NULL) : (n >= 1 ? argv[0] : NULL);
    if (n < 0 || n > (plain ? 2 : 1) || (v && strcmp(v, "on") && strcmp(v, "off"))) {
        printf("usage: tls [on | off], tls plain [on | off]\n");
        return;
    }
    if (v && !(plain ? tls_plain_set(strcmp(v, "on") == 0) : tls_offload_set(strcmp(v, "on") == 0))) {
        printf("tls: couldn't save it\n");
    }
    tls_state st;
    tls_offload_status(&st);
    printf("tls: offload %s, ports %d and %d (secure), %d of %d sessions open, %lu since boot"
           " (%lu refused)\n", tls_offload_on() ? "on" : "off", TLS_PORT, TLS_PSK_PORT, st.open,
           TLS_SESSIONS_MAX, (unsigned long)st.total, (unsigned long)st.refused);
    printf("tls: plain TLS1 on %d %s (setting %s, %d devices paired)\n", TLS_PORT,
           tls_plain_allowed() ? "takes requests" : "answers ERR OFF", tls_plain_on() ? "on" : "off",
           pair_count());
}

// proxy [on|off], proxy pictures off|grey|colour, proxy width 160|320,
// proxy page 16|30|60, proxy wiki on|off: the web proxy for the PDA's
// browser, saved to NVS, and how it's doing.
static void cmd_proxy(char *args)
{
    static const char *const pics[] = {"off", "grey", "colour"};
    char *argv[3];
    int n = cmdargs_split(args, argv, NULL, 3);
    int pic = -1;
    if (n == 2 && !strcmp(argv[0], "pictures")) {
        for (int i = 0; i < 3; i++) {
            if (!strcmp(argv[1], pics[i])) {
                pic = i;
            }
        }
    }
    bool width = n == 2 && !strcmp(argv[0], "width") && (!strcmp(argv[1], "160") || !strcmp(argv[1], "320"));
    bool pagekb = n == 2 && !strcmp(argv[0], "page") &&
                  (!strcmp(argv[1], "16") || !strcmp(argv[1], "30") || !strcmp(argv[1], "60"));
    bool onoff = n == 1 && (!strcmp(argv[0], "on") || !strcmp(argv[0], "off"));
    bool wiki = n == 2 && !strcmp(argv[0], "wiki") && (!strcmp(argv[1], "on") || !strcmp(argv[1], "off"));
    if (n < 0 || (n > 0 && pic < 0 && !width && !pagekb && !onoff && !wiki)) {
        printf("usage: proxy [on | off | pictures off|grey|colour | width 160|320 | page 16|30|60 | wiki on|off]\n");
        return;
    }
    bool saved = true;
    if (onoff) {
        saved = webproxy_set(strcmp(argv[0], "on") == 0);
    } else if (pic >= 0) {
        saved = webproxy_set_pictures((webproxy_pictures_mode)pic);
    } else if (width) {
        saved = webproxy_set_picture_width(strcmp(argv[1], "320") ? 160 : 320);
    } else if (pagekb) {
        saved = webproxy_set_page_kb(atoi(argv[1]));
    } else if (wiki) {
        saved = webproxy_set_wiki(strcmp(argv[1], "on") == 0);
    }
    if (!saved) {
        printf("proxy: couldn't save it\n");
    }
    webproxy_state st;
    webproxy_status(&st);
    printf("proxy: %s, port %d and /go, pages of %d KB, pictures %s %d px wide, Wikipedia mode %s, %d fetching\n",
           st.on ? "on" : "off", WEBPROXY_PORT, webproxy_page_kb(), pics[webproxy_pictures()],
           webproxy_picture_width(), webproxy_wiki() ? "on" : "off", st.busy);
    printf("proxy: %lu fetches, %lu errors, %lu KB in, %lu KB out, %d pages cached (%lu KB),"
           " %d hosts HTTP only, %lu pictures, %lu blank\n", (unsigned long)st.fetches, (unsigned long)st.errors,
           (unsigned long)st.kb_in, (unsigned long)st.kb_out, st.cached, (unsigned long)st.cache_kb,
           st.http_only, (unsigned long)st.pictures, (unsigned long)st.blanks);
    printf("proxy: worker stack %d bytes free at lowest\n", st.stack_free);
    if (st.last_error[0]) {
        printf("proxy: last error %s\n", st.last_error);
    }
}

// devices, devices rm NAME, devices mv NAME NEW: devices paired for the
// secure IR link. Pairing is in Settings, since the key goes on the screen.
static void cmd_devices(char *args)
{
    char *argv[4];
    int n = cmdargs_split(args, argv, NULL, 4);
    pair_result r = PAIR_OK;
    if (n == 2 && strcmp(argv[0], "rm") == 0) {
        r = pair_forget(argv[1]);
    } else if (n == 3 && strcmp(argv[0], "mv") == 0) {
        r = pair_rename(argv[1], argv[2]);
    } else if (n != 0) {
        printf("usage: devices, devices rm NAME, devices mv NAME NEW\n");
        return;
    }
    if (r != PAIR_OK) {
        printf("devices: %s\n", pairlist_result_text(r));
        return;
    }
    char names[PAIR_MAX][PAIR_ID_MAX + 1];
    int count = pair_names(names);
    printf("devices: %d of %d paired%s\n", count, PAIR_MAX, count ? ":" : ", pair one in Settings");
    for (int i = 0; i < count; i++) {
        printf("  %s\n", names[i]);
    }
}

static void run_command(char *line)
{
    while (*line == ' ' || *line == '\t') {
        line++;
    }
    char *args = line + strcspn(line, " \t");
    if (*args) {
        *args++ = 0;
    }
    if (strcmp(line, "ls") == 0) {
        if (!take_volume("ls")) {
            return;
        }
        if (storage_available()) {
            list_dir(STORAGE_INBOX);
            list_dir(STORAGE_OUTBOX);
        } else {
            printf("ls: storage isn't available\n");
        }
        storage_release();
    } else if (strcmp(line, "usb") == 0) {
        cmd_usb();
    } else if (strcmp(line, "irhost") == 0) {
        cmd_irhost(args);
    } else if (strcmp(line, "usbmode") == 0) {
        cmd_usbmode(args);
    } else if (strcmp(line, "irspeed") == 0) {
        cmd_irspeed(args);
    } else if (strcmp(line, "send") == 0) {
        cmd_send(args);
    } else if (strcmp(line, "format") == 0) {
        if (strcmp(args + strspn(args, " \t"), "yes") != 0) {
            printf("format erases everything in %s; type \"format yes\" to do it\n", STORAGE_BASE);
            return;
        }
        if (!take_volume("format")) {
            return;
        }
        send_cmd c = {.kind = CMD_FORMAT};
        xQueueSend(cmd_q, &c, portMAX_DELAY);
    } else if (strcmp(line, "cancel") == 0) {
        control_cancel(0);
    } else if (strcmp(line, "wifi") == 0) {
        cmd_wifi(args);
    } else if (strcmp(line, "tz") == 0) {
        cmd_tz(args);
    } else if (strcmp(line, "net") == 0) {
        cmd_net();
    } else if (strcmp(line, "phone") == 0) {
        cmd_phone(args);
    } else if (strcmp(line, "input") == 0) {
        ui_print_input();
    } else if (strcmp(line, "webpass") == 0) {
        cmd_webpass(args);
    } else if (strcmp(line, "tls") == 0) {
        cmd_tls(args);
    } else if (strcmp(line, "proxy") == 0) {
        cmd_proxy(args);
    } else if (strcmp(line, "devices") == 0) {
        cmd_devices(args);
    } else if (*line) {
        printf("commands: ls, send PATH [ADDR], cancel, format yes, usb, usbmode [computer | drive], irspeed [9600 | ... | 115200], irhost [wifi on|off | key [new]],"
               " wifi [SSID PASSWORD | off], tz [TZ], net, phone, input, webpass [PASSWORD | off],"
               " tls [on | off], tls plain [on | off], proxy [on | off | pictures off|grey|colour | width 160|320 | page 16|30|60 | wiki on|off], devices [rm NAME | mv NAME NEW]\n");
    }
}

// A wifi or webpass line with arguments may hold a password, so it isn't
// echoed.
static bool has_secret(const char *line)
{
    line += strspn(line, " \t");
    size_t n = strcspn(line, " \t");
    return line[n] && ((n == 4 && strncmp(line, "wifi", 4) == 0) || (n == 7 && strncmp(line, "webpass", 7) == 0));
}

static void console_task(void *arg)
{
    // The driver for reading; the log keeps writing through it.
    ESP_ERROR_CHECK(uart_driver_install(UART_NUM_0, 512, 0, 0, NULL, 0));
    uart_vfs_dev_use_driver(UART_NUM_0);
    char line[200];
    size_t len = 0;
    bool too_long = false;
    for (;;) {
        uint8_t ch;
        if (uart_read_bytes(UART_NUM_0, &ch, 1, portMAX_DELAY) != 1) {
            continue;
        }
        if (ch == '\r' || ch == '\n') {
            if (too_long) {
                printf("line too long\n");
            } else if (len) {
                line[len] = 0;
                if (has_secret(line)) {
                    printf("> %.*s ...\n", (int)strcspn(line + strspn(line, " \t"), " \t"),
                           line + strspn(line, " \t"));
                } else {
                    printf("> %s\n", line);
                }
                run_command(line);
            }
            memset(line, 0, sizeof(line));
            len = 0;
            too_long = false;
        } else if (ch == 8 || ch == 0x7f) {
            if (len) {
                len--;
            }
        } else if (len + 1 < sizeof(line)) {
            line[len++] = (char)ch;
        } else {
            too_long = true;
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
    ESP_ERROR_CHECK(uart_set_rx_timeout(IR_UART, RX_TOUT));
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

    // NVS for the USB mode, the Wi-Fi network and time zone.
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        err = nvs_flash_init();
    }
    ESP_ERROR_CHECK(err);
    usbhost_load_settings();
    ir_speed_load();

    // Before the irda task: storage writes stall the cache, so they happen
    // in the storage task. CONFIG_UART_ISR_IN_IRAM keeps UART1 receiving
    // meanwhile. The native USB port is a drive for a computer or a host
    // for a flash drive, never both.
    storage_init(usbhost_mode() == USB_MODE_COMPUTER);
    // The IR host link, with its serial port next to the drive in Computer
    // mode.
    if (!hostlink_start(usbhost_mode() == USB_MODE_COMPUTER)) {
        ESP_LOGE(TAG, "no IR host link over USB");
    }
    hostlink_raw_set_wake(raw_wake);
    if (usbhost_mode() == USB_MODE_DRIVE && !usbhost_start()) {
        ESP_LOGE(TAG, "no flash drives");
    }

    if (!pair_init()) {
        ESP_LOGE(TAG, "pairing: out of memory");
    }
    // lwIP, PPP and Wi-Fi.
    ESP_ERROR_CHECK(esp_netif_init());
    bool ppp_ok = pppserver_init();
    if (!ppp_ok) {
        ESP_LOGE(TAG, "PPP server: out of memory");
    }
    if (!bbs_init()) {
        ESP_LOGE(TAG, "BBS calls: out of memory, every number goes to the internet");
    }
    wifi_init();
    if (!irtcp_init()) {
        ESP_LOGE(TAG, "IR host link on Wi-Fi: out of memory");
    }
    if (ppp_ok && !tls_offload_init()) {
        ESP_LOGE(TAG, "TLS offload: out of memory");
    }
    if (ppp_ok && !webproxy_init()) {
        ESP_LOGE(TAG, "web proxy: out of memory");
    }
    ESP_LOGI(TAG, "free heap %u bytes internal, %u PSRAM",
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));

    log_q = xQueueCreate(64, sizeof(log_ev));
    cmd_q = xQueueCreate(4, sizeof(send_cmd));
    xTaskCreate(log_task, "irlog", 4096, NULL, 2, NULL);
    // Core 1, away from Wi-Fi and lwIP on core 0, for the IrLAP turnaround.
    xTaskCreatePinnedToCore(irda_task, "irda", 8192, NULL, 10, NULL, 1);
    xTaskCreate(console_task, "console", 6144, NULL, 3, NULL);
    ui_start();
    led_start();
    web_start();
}
