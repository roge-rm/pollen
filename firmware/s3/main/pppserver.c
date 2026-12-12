// SPDX-License-Identifier: GPL-3.0-or-later
// See pppserver.h. One PPPoS control block lives for good and listens once
// per call. Palm OS asks for an address and both DNS servers (RFC 1877) in
// IPCP and takes no authentication, which is what's set here; VJ header
// compression is off in sdkconfig so NAPT sees whole headers.
#include "pppserver.h"
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "lwip/tcpip.h"
#include "lwip/dns.h"
#include "lwip/timeouts.h"
#include "lwip/lwip_napt.h"
#include "netif/ppp/pppapi.h"
#include "netif/ppp/pppos.h"
#include "bytering.h"
#include "wifi.h"

static const char *TAG = "ppp";

// lwIP's output to the PDA. A few seconds at 115200, in PSRAM if there is.
#define RING_BIG   16384
#define RING_SMALL 4096
// DNS for the PDA when Wi-Fi has none.
#define FALLBACK_DNS1 "1.1.1.1"
#define FALLBACK_DNS2 "1.0.0.1"

static ppp_pcb *pcb;
static struct netif ppp_netif;
static bytering ring;

// Owned by the tcpip thread.
static uint32_t want_call;      // a call to listen for once the PCB is dead
static uint32_t listen_call;    // the call being served
static bool listening;          // ppp_listen was called, status_cb not yet
static bool live;               // output goes to the line

// tcpip thread to irda task.
// The ring holds output for flush_call from flush_pos on.
static atomic_uint flush_pos, flush_call;
static atomic_uint ended_call;  // PPP ended on its own for this call
static atomic_uint peer_ip;
static atomic_uint ring_drops;

// Irda task, read by the console.
static uint32_t call;           // the call on the line, counting up
static bool online;
static uint32_t flush_seen;     // flush_call as last applied
static bool pending_start, pending_stop;   // tcpip_try_callback failed, post again
static atomic_uint server_ip;   // Pollen's address for the current call
static bool warned;
static atomic_uint bytes_in, bytes_out, rx_drops, calls;

static const char *phase_name(int phase)
{
    static const char *names[] = {"dead", "master", "holdoff", "initialize", "serial",
                                  "dormant", "establish", "authenticate", "callback",
                                  "network", "running", "terminate", "disconnect"};
    return phase >= 0 && phase < (int)(sizeof(names) / sizeof(names[0])) ? names[phase] : "?";
}

static const char *err_name(int err)
{
    static const char *names[] = {"none", "bad parameter", "can't open", "device",
                                  "out of memory", "closed here", "ended by the PDA",
                                  "authentication", "protocol", "peer dead", "idle",
                                  "connect time", "loopback"};
    return err >= 0 && err < (int)(sizeof(names) / sizeof(names[0])) ? names[err] : "?";
}

// --- tcpip thread ---

static u32_t output_cb(ppp_pcb *p, const void *data, u32_t len, void *ctx)
{
    if (!live) {
        return len;     // a closing session talking to a line that's gone
    }
    if (!bytering_put(&ring, data, len)) {
        atomic_fetch_add(&ring_drops, 1);
        return 0;
    }
    return len;
}

static void dns_for_peer(int index, const char *fallback)
{
    ip4_addr_t a;
    const ip_addr_t *d = dns_getserver((u8_t)index);
    if (d && IP_IS_V4(d) && !ip4_addr_isany_val(*ip_2_ip4(d))) {
        ip4_addr_copy(a, *ip_2_ip4(d));
    } else {
        ip4addr_aton(fallback, &a);
    }
    ppp_set_ipcp_dnsaddr(pcb, index, &a);
}

// The PPP addresses for a call: 192.168.250.0/24, or 192.168.251.0/24 when
// Wi-Fi's own network uses the first.
static void pick_addresses(void)
{
    ip4_addr_t ours, theirs, def;
    ip4addr_aton("192.168.250.0", &def);
    bool clash = (wifi_ip() & 0x00ffffff) == (def.addr & 0x00ffffff);
    ip4addr_aton(clash ? PPP_ALT_SERVER_IP : PPP_SERVER_IP, &ours);
    ip4addr_aton(clash ? PPP_ALT_PEER_IP : PPP_PEER_IP, &theirs);
    ppp_set_ipcp_ouraddr(pcb, &ours);
    ppp_set_ipcp_hisaddr(pcb, &theirs);
    atomic_store(&server_ip, ours.addr);
}

static void try_listen(void)
{
    if (!want_call || listening || pcb->phase != PPP_PHASE_DEAD) {
        return;
    }
    pick_addresses();
    listen_call = want_call;
    want_call = 0;
    // Whatever the last session left in the ring is stale.
    atomic_store(&flush_pos, bytering_head(&ring));
    atomic_store(&flush_call, listen_call);
    atomic_store(&peer_ip, 0);
    dns_for_peer(0, FALLBACK_DNS1);
    dns_for_peer(1, FALLBACK_DNS2);
    live = true;
    listening = ppp_listen(pcb) == ERR_OK;
    if (!listening) {
        live = false;
        atomic_store(&ended_call, listen_call);
        ESP_LOGW(TAG, "can't listen");
    }
}

static void deferred_listen(void *arg)
{
    try_listen();
}

static void status_cb(ppp_pcb *p, int err, void *ctx)
{
    if (err == PPPERR_NONE) {
        struct netif *n = ppp_netif(p);
        atomic_store(&peer_ip, ip4_addr_get_u32(netif_ip4_gw(n)));
        ip_napt_enable_netif(n, 1);
        char peer[16], dns[16];
        ip4addr_ntoa_r(netif_ip4_gw(n), peer, sizeof(peer));
        ip4_addr_t d = {.addr = p->ipcp_allowoptions.dnsaddr[0]};
        ip4addr_ntoa_r(&d, dns, sizeof(dns));
        ESP_LOGI(TAG, "PPP up: PDA %s, DNS %s, MTU %u, NAPT %s, Wi-Fi %s", peer, dns,
                 (unsigned)n->mtu, n->napt ? "on" : "off", wifi_connected() ? "up" : "down");
        return;
    }
    if (!listening) {
        return;     // ppp_close on a dead PCB reports too
    }
    listening = false;
    if (live) {
        // Not closed from our side: the PDA ended it or LCP gave up.
        live = false;
        atomic_store(&ended_call, listen_call);
    }
    atomic_store(&peer_ip, 0);
    ESP_LOGI(TAG, "PPP down (%s): in %u bytes, out %u bytes, ring drops %u", err_name(err),
             (unsigned)atomic_load(&bytes_in), (unsigned)atomic_load(&bytes_out),
             (unsigned)atomic_load(&ring_drops));
    if (want_call) {
        // A new call came while this one was closing.
        sys_timeout(10, deferred_listen, NULL);
    }
}

static void do_start(void *arg)
{
    if (!pcb) {
        return;
    }
    want_call = (uint32_t)(uintptr_t)arg;
    try_listen();
}

static void do_stop(void *arg)
{
    if (!pcb) {
        return;
    }
    want_call = 0;
    live = false;
    if (pcb->phase != PPP_PHASE_DEAD) {
        // No carrier any more: a running link drops at once, an earlier
        // phase lets LCP time out.
        ppp_close(pcb, pcb->phase == PPP_PHASE_RUNNING);
    }
}

// --- app_main ---

bool pppserver_init(void)
{
    uint32_t size = RING_BIG;
    uint8_t *buf = heap_caps_malloc(size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!buf) {
        size = RING_SMALL;
        buf = heap_caps_malloc(size, MALLOC_CAP_8BIT);
    }
    if (!buf) {
        return false;
    }
    bytering_init(&ring, buf, size);
    pcb = pppapi_pppos_create(&ppp_netif, output_cb, status_cb, NULL);
    if (!pcb) {
        return false;
    }
    ip4_addr_t ours;
    ip4addr_aton(PPP_SERVER_IP, &ours);
    atomic_store(&server_ip, ours.addr);
    return true;
}

// --- irda task ---

// The stop always goes before a start, so a late stop can't end the new call.
static void post(void)
{
    if (pending_stop
        && tcpip_try_callback(do_stop, NULL) == ERR_OK) {
        pending_stop = false;
    }
    if (pending_start && !pending_stop
        && tcpip_try_callback(do_start, (void *)(uintptr_t)call) == ERR_OK) {
        pending_start = false;
    }
}

void pppserver_start(void)
{
    call++;
    online = true;
    atomic_store(&bytes_in, 0);
    atomic_store(&bytes_out, 0);
    atomic_fetch_add(&calls, 1);
    if (!pcb) {
        // No PPP to serve the call: the pump hangs the line up.
        if (!warned) {
            warned = true;
            ESP_LOGE(TAG, "PPP server isn't available, hanging up");
        }
        atomic_store(&ended_call, call);
        return;
    }
    pending_start = true;
    post();
}

void pppserver_rx(const uint8_t *data, size_t n)
{
    if (!online || !n || !pcb) {
        return;
    }
    atomic_fetch_add(&bytes_in, n);
    // Copies into a pbuf and queues it for the tcpip thread; never waits.
    if (pppos_input_tcpip(pcb, data, (int)n) != ERR_OK) {
        atomic_fetch_add(&rx_drops, n);
    }
}

void pppserver_stop(void)
{
    online = false;
    if (!pcb) {
        return;
    }
    pending_start = false;
    pending_stop = true;
    post();
}

void pppserver_pump(dialup *d)
{
    if (pcb) {
        post();
        unsigned fc = atomic_load(&flush_call);
        if (fc != flush_seen) {
            flush_seen = fc;
            bytering_skip_to(&ring, atomic_load(&flush_pos));
        }
    }
    if (!online) {
        return;
    }
    if (atomic_load(&ended_call) == call) {
        online = false;
        dialup_hang_up(d);
        return;
    }
    if (!pcb) {
        return;
    }
    // Until lwIP listens for this call, what's in the ring is the last one's.
    if (flush_seen != call) {
        return;
    }
    for (;;) {
        size_t room = dialup_send_room(d);
        const uint8_t *p;
        size_t n = bytering_peek(&ring, &p);
        if (!room || !n) {
            break;
        }
        size_t sent = dialup_send(d, p, n < room ? n : room);
        bytering_consume(&ring, sent);
        atomic_fetch_add(&bytes_out, sent);
        if (!sent) {
            break;
        }
    }
}

void pppserver_status(pppserver_state *st)
{
    st->phase = pcb ? phase_name(pcb->phase) : "none";
    st->line = online;
    st->napt = ppp_netif.napt;
    st->server_ip = atomic_load(&server_ip);
    st->peer_ip = atomic_load(&peer_ip);
    st->bytes_in = atomic_load(&bytes_in);
    st->bytes_out = atomic_load(&bytes_out);
    st->ring_drops = atomic_load(&ring_drops);
    st->rx_drops = atomic_load(&rx_drops);
    st->calls = atomic_load(&calls);
}

void pppserver_netif_name(char *out, size_t size)
{
    snprintf(out, size, "%c%c%u", ppp_netif.name[0], ppp_netif.name[1], (unsigned)ppp_netif.num);
}
