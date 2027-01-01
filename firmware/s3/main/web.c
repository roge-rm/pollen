// SPDX-License-Identifier: GPL-3.0-or-later
// The web pages (web.h). Every page is built whole in a PSRAM buffer and
// sent with a Content-Length, since old browsers may not take chunked
// replies. Downloads write their own headers for the same reason.
#include <stdio.h>
#include <stdlib.h>
#include <stdarg.h>
#include <string.h>
#include <errno.h>
#include <dirent.h>
#include <time.h>
#include <sys/stat.h>
#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_random.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "esp_vfs_fat.h"
#include "nvs.h"
#include "mdns.h"
#include "lwip/sockets.h"
#include "lwip/inet.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "web.h"
#include "webform.h"
#include "webcss.h"
#include "wifi.h"
#include "storage.h"
#include "phonefile.h"
#include "pppserver.h"
#include "bbs.h"
#include "pair.h"
#include "tls.h"
#include "webproxy.h"
#include "uistate.h"
#include "uimodel.h"
#include "tzlist.h"
#include "usbhost.h"
#include "usbfiles.h"
#include "hostlink.h"
#include "irtcp.h"
#include "control.h"

static const char *TAG = "web";

#define NVS_NS "pollen"
#define NVS_KEY "webpass"
// File pages wait this long for the computer to let go of the drive.
#define DRIVE_WAIT_MS 4000
// 33 KB: room for as many file rows as plain pages had in 32 KB.
#define PAGE_MAX 33792
#define PAGE_TAIL 64             // kept free for the page's end
#define BODY_MAX 2048            // urlencoded forms
#define IO_SIZE 4096             // file transfer chunks
#define QUERY_MAX (3 * 255 + 32)   // a name of 255 bytes, encoded
// Uploaded names are cut to what a beam sends whole (OBEX_NAME_UNITS).
#define NAME_UNITS 79
#define WEB_NAME_MAX 256
#define PATH_MAX_LEN (sizeof(STORAGE_OUTBOX) + WEB_NAME_MAX + 8)
// Rejected uploads with more unread than this close the connection instead
// of reading the rest.
#define DRAIN_MAX 65536
// Wrong passwords wait this long, to slow guessing.
#define AUTH_FAIL_MS 500

// Everything big, in PSRAM. The server task is the only user.
typedef struct {
    char page[PAGE_MAX];
    char body[BODY_MAX];
    char query[QUERY_MAX];
    uint8_t io[IO_SIZE];
    char enc[WEB_NAME_MAX * 3 + 8];      // a name URL-encoded
    web_mp mp;
    wifi_net nets[WIFI_SCAN_MAX];
    phonebook pb;
    char path[PATH_MAX_LEN];
    char path2[PATH_MAX_LEN];
} web_mem;

static web_mem *mem;
// Held for as long as a page has the drive. A format takes it without
// waiting, so it can't start under an open file here.
static SemaphoreHandle_t drive_mx;
static size_t plen;
static bool pfull;
static char token[17];                   // per boot, in every changing form
static char try_ssid[WIFI_SSID_MAX + 1]; // the last join from the Wi-Fi page

// --- Page building ---

static void pf(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void pf(const char *fmt, ...)
{
    if (pfull) {
        return;
    }
    size_t room = PAGE_MAX - PAGE_TAIL - plen;
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(mem->page + plen, room, fmt, ap);
    va_end(ap);
    if (n < 0 || (size_t)n >= room) {
        pfull = true;
        mem->page[plen] = 0;
    } else {
        plen += (size_t)n;
    }
}

// Text from outside (names, SSIDs, the phone book), escaped.
static void pe(const char *s)
{
    char seg[49], tmp[300];
    while (*s && !pfull) {
        size_t n = strnlen(s, sizeof(seg) - 1);
        memcpy(seg, s, n);
        seg[n] = 0;
        s += n;
        web_escape(seg, tmp, sizeof(tmp));
        pf("%s", tmp);
    }
}

// A query value, URL-encoded (and so safe in an attribute too).
static void pu(const char *s)
{
    web_url_encode(s, mem->enc, sizeof(mem->enc));
    pf("%s", mem->enc);
}

// The links at the top; page_start marks the page's own.
enum { NAV_NONE = -1, NAV_STATUS, NAV_WIFI, NAV_TZ, NAV_PHONE, NAV_FILES, NAV_PASS };
static const char *const nav_links[][2] = {
    {"/", "Status"}, {"/wifi", "Wi-Fi"}, {"/tz", "Time"},
    {"/phone", "Phone"}, {"/files", "Files"}, {"/pass", "Password"},
};

// Pages are plain HTML that reads fine with the stylesheet ignored: the
// pipes between the links are only hidden by it.
static void page_start(const char *title, const char *refresh, int nav)
{
    plen = 0;
    pfull = false;
    pf("<!DOCTYPE html><html><head><title>Pollen: %s</title>"
       "<meta name=\"viewport\" content=\"width=device-width,initial-scale=1\">"
       "<link rel=\"stylesheet\" href=\"" WEB_CSS_URL "\">", title);
    if (refresh) {
        pf("<meta http-equiv=\"refresh\" content=\"3;url=%s\">", refresh);
    }
    pf("</head><body><div class=\"top\"><div class=\"logo\"><b>Pollen</b></div><div class=\"nav\">");
    for (int i = 0; i < (int)(sizeof(nav_links) / sizeof(nav_links[0])); i++) {
        pf("%s<a href=\"%s\"%s>%s</a>", i ? " <i>|</i> " : "", nav_links[i][0],
           i == nav ? " class=\"on\"" : "", nav_links[i][1]);
    }
    pf("</div></div><div class=\"main\"><h3>%s</h3>", title);
}

// A panel around a part of a page, closed with card_end.
static void card(const char *heading)
{
    pf("<div class=\"card\">");
    if (heading) {
        pf("<h4>%s</h4>", heading);
    }
}

static void card_end(void)
{
    pf("</div>");
}

// Used space as a bar under a free-space line.
static void space_bar(uint32_t free_kb, uint32_t total_kb)
{
    if (total_kb && total_kb != UINT32_MAX && free_kb <= total_kb) {
        pf("<div class=\"bar\"><div style=\"width:%d%%\"></div></div>",
           ui_percent(total_kb - free_kb, total_kb));
    }
}

static esp_err_t page_send(httpd_req_t *req, const char *status)
{
    if (pfull) {
        plen += (size_t)snprintf(mem->page + plen, PAGE_TAIL, "<p>(cut short)");
    }
    plen += (size_t)snprintf(mem->page + plen, PAGE_MAX - plen, "</div></body></html>");
    httpd_resp_set_status(req, status ? status : "200 OK");
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-cache");
    return httpd_resp_send(req, mem->page, (ssize_t)plen);
}

// A note at the top of a page: "ok" or "err" in bold.
static void note(const char *text)
{
    if (text && *text) {
        pf("<p class=\"note\"><b>");
        pe(text);
        pf("</b></p>");
    }
}

static void token_field(void)
{
    pf("<input type=\"hidden\" name=\"t\" value=\"%s\">", token);
}

static esp_err_t message_page(httpd_req_t *req, const char *status, const char *title,
                              const char *text, const char *back)
{
    page_start(title, NULL, NAV_NONE);
    card(NULL);
    pf("<p>");
    pe(text);
    pf("</p>");
    if (back) {
        pf("<p><a href=\"%s\">Back</a></p>", back);
    }
    card_end();
    return page_send(req, status);
}

// --- Password ---

static bool pass_get(char out[WEB_PASS_MAX + 1])
{
    out[0] = 0;
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READONLY, &h) != ESP_OK) {
        return false;
    }
    size_t len = WEB_PASS_MAX + 1;
    esp_err_t err = nvs_get_str(h, NVS_KEY, out, &len);
    nvs_close(h);
    if (err != ESP_OK) {
        out[0] = 0;
        return false;
    }
    return out[0] != 0;
}

bool web_pass_is_set(void)
{
    char p[WEB_PASS_MAX + 1];
    bool set = pass_get(p);
    memset(p, 0, sizeof(p));
    return set;
}

bool web_pass_set(const char *pass)
{
    bool off = !pass || !*pass;
    if (!off && !web_pass_valid(pass)) {
        return false;
    }
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) != ESP_OK) {
        return false;
    }
    esp_err_t err = off ? nvs_erase_key(h, NVS_KEY) : nvs_set_str(h, NVS_KEY, pass);
    if (err == ESP_ERR_NVS_NOT_FOUND) {
        err = ESP_OK;
    }
    if (err == ESP_OK) {
        err = nvs_commit(h);
    }
    nvs_close(h);
    ESP_LOGI(TAG, "web password %s", err != ESP_OK ? "not saved" : off ? "off" : "set");
    return err == ESP_OK;
}

static void ip_str(char *out, size_t size, uint32_t ip)
{
    const uint8_t *b = (const uint8_t *)&ip;
    snprintf(out, size, "%u.%u.%u.%u", b[0], b[1], b[2], b[3]);
}

// --- Who's asking ---

// The PDA on the dial-up line: the peer address of the call that's up,
// in 192.168.250.0/24 or 192.168.251.0/24. A host on the Wi-Fi side can't
// use that address, since the replies go out over PPP.
static bool from_pda(httpd_req_t *req)
{
    struct sockaddr_storage ss;
    socklen_t len = sizeof(ss);
    if (getpeername(httpd_req_to_sockfd(req), (struct sockaddr *)&ss, &len) != 0) {
        return false;
    }
    uint32_t addr;
    if (ss.ss_family == AF_INET) {
        addr = ((struct sockaddr_in *)&ss)->sin_addr.s_addr;
#if CONFIG_LWIP_IPV6
    } else if (ss.ss_family == AF_INET6) {
        // IPv4 on the server's IPv6 socket: ::ffff:a.b.c.d
        const uint8_t *a = ((struct sockaddr_in6 *)&ss)->sin6_addr.s6_addr;
        static const uint8_t mapped[12] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xff, 0xff};
        if (memcmp(a, mapped, 12) != 0) {
            return false;
        }
        memcpy(&addr, a + 12, 4);
#endif
    } else {
        return false;
    }
    uint32_t host = ntohl(addr);
    if ((host & 0xffffff00u) != 0xc0a8fa00u && (host & 0xffffff00u) != 0xc0a8fb00u) {
        return false;
    }
    pppserver_state st;
    pppserver_status(&st);
    return st.line && st.peer_ip && st.peer_ip == addr;
}

// True if the request may go on. Otherwise the reply has been sent: the
// set-a-password page, or a 401 asking for it.
static bool allowed(httpd_req_t *req, esp_err_t *ret)
{
    // A Host that isn't Pollen's is a page elsewhere using a DNS name that
    // points here. Old browsers that send no Host are let through.
    size_t hlen = httpd_req_get_hdr_value_len(req, "Host");
    if (hlen) {
        char host[64], sta[16] = "";
        uint32_t ip = wifi_ip();
        if (ip) {
            ip_str(sta, sizeof(sta), ip);
        }
        if (hlen >= sizeof(host) || httpd_req_get_hdr_value_str(req, "Host", host, sizeof(host)) != ESP_OK ||
            !web_host_ok(host, sta)) {
            *ret = message_page(req, "400 Bad Request", "Wrong address",
                                "Open Pollen as http://pollen.local or by its address.", NULL);
            return false;
        }
    }
    if (from_pda(req)) {
        return true;
    }
    char pass[WEB_PASS_MAX + 1];
    if (!pass_get(pass)) {
        page_start("Set a password", NULL, NAV_NONE);
        card(NULL);
        pf("<p>The web pages need a password before they can be used over Wi-Fi. Set one:</p><ul>"
           "<li>on Pollen's screen, Settings &gt; Wi-Fi &gt; Web password</li>"
           "<li>from the serial console: webpass PASSWORD</li>"
           "<li>from the PDA's browser while dialled in: http://192.168.250.1/pass</li></ul>"
           "<p>Then log in as %s.</p></div>", WEB_USER);
        *ret = page_send(req, "403 Forbidden");
        return false;
    }
    char hdr[160];
    bool ok = httpd_req_get_hdr_value_str(req, "Authorization", hdr, sizeof(hdr)) == ESP_OK &&
              web_basic_auth(hdr, WEB_USER, pass);
    memset(pass, 0, sizeof(pass));
    memset(hdr, 0, sizeof(hdr));
    if (ok) {
        return true;
    }
    if (httpd_req_get_hdr_value_len(req, "Authorization")) {
        vTaskDelay(pdMS_TO_TICKS(AUTH_FAIL_MS));
    }
    httpd_resp_set_hdr(req, "WWW-Authenticate", "Basic realm=\"Pollen\"");
    *ret = message_page(req, "401 Unauthorized", "Password", "Log in as pollen with the web password.", NULL);
    return false;
}

// Reads an urlencoded form into mem->body. False after sending an error.
static bool read_form(httpd_req_t *req, esp_err_t *ret)
{
    if (req->content_len >= BODY_MAX) {
        *ret = message_page(req, "413 Content Too Large", "Too big", "That form is too big.", "/");
        return false;
    }
    size_t got = 0;
    int timeouts = 0;
    while (got < req->content_len) {
        int n = httpd_req_recv(req, mem->body + got, req->content_len - got);
        if (n == HTTPD_SOCK_ERR_TIMEOUT && ++timeouts < 3) {
            continue;
        }
        if (n <= 0) {
            *ret = ESP_FAIL;
            return false;
        }
        got += (size_t)n;
    }
    mem->body[got] = 0;
    return true;
}

// A form that changes something: allowed, read, and with this boot's token.
static bool changing_form(httpd_req_t *req, esp_err_t *ret)
{
    if (!allowed(req, ret) || !read_form(req, ret)) {
        return false;
    }
    char t[sizeof(token)];
    if (!web_form_get(mem->body, "t", t, sizeof(t)) || !web_same(t, token)) {
        *ret = message_page(req, "403 Forbidden", "Out of date",
                            "That form is from before Pollen restarted. Open the page again and retry.", "/");
        return false;
    }
    return true;
}

static void wipe_body(void)
{
    memset(mem->body, 0, BODY_MAX);
}

// --- The drive ---

// Holds the drive for a file page. False after sending the busy page or
// the no-storage page; then there's no hold.
static void drop_drive(void)
{
    storage_release();
    xSemaphoreGive(drive_mx);
}

static bool take_drive(httpd_req_t *req, esp_err_t *ret)
{
    xSemaphoreTake(drive_mx, portMAX_DELAY);
    if (!storage_acquire_wait(DRIVE_WAIT_MS)) {
        xSemaphoreGive(drive_mx);
        *ret = message_page(req, "503 Service Unavailable", "Drive busy",
                            "The computer is using the drive, try again in a moment.", "/files");
        return false;
    }
    if (!storage_available()) {
        drop_drive();
        *ret = message_page(req, "503 Service Unavailable", "No storage",
                            "The storage isn't formatted. Format it from Pollen's screen (Settings > Files).", "/");
        return false;
    }
    return true;
}

static const char *folder_path(const char *d)
{
    if (strcmp(d, "in") == 0) {
        return STORAGE_INBOX;
    }
    if (strcmp(d, "out") == 0) {
        return STORAGE_OUTBOX;
    }
    return NULL;
}

// A path on the flash drive (usbfiles.h): not the root, and fits.
static bool drive_rel_ok(const char *rel)
{
    return rel[0] && upath_ok(rel) && strlen(rel) + sizeof(USBHOST_BASE) + 1 < PATH_MAX_LEN;
}

// d and n from a query or form: the folder and a plain name in it, or for
// d=usb a path on the flash drive. Fills mem->path. False after sending an
// error page.
static bool file_arg(httpd_req_t *req, const char *src, char *name, esp_err_t *ret)
{
    char d[8];
    const char *dir = NULL;
    if (web_form_get(src, "d", d, sizeof(d))) {
        dir = folder_path(d);
        if (strcmp(d, "usb") == 0) {
            if (!web_form_get(src, "n", name, WEB_NAME_MAX) || !drive_rel_ok(name)) {
                *ret = message_page(req, "400 Bad Request", "No such file", "That isn't a file on the drive.", "/files");
                return false;
            }
            snprintf(mem->path, sizeof(mem->path), USBHOST_BASE "/%s", name);
            return true;
        }
    }
    if (!dir || !web_form_get(src, "n", name, WEB_NAME_MAX) || !web_name_ok(name)) {
        *ret = message_page(req, "400 Bad Request", "No such file", "That isn't a file Pollen has.", "/files");
        return false;
    }
    snprintf(mem->path, sizeof(mem->path), "%s/%s", dir, name);
    return true;
}

// --- Status ---

static const char *fail_text(wifi_fail f)
{
    switch (f) {
    case WIFI_FAIL_PASSWORD: return "wrong password";
    case WIFI_FAIL_NOT_FOUND: return "network not found";
    case WIFI_FAIL_TIMEOUT: return "no answer in 20 s";
    default: return "couldn't connect";
    }
}

static void wifi_row(void)
{
    char ssid[WIFI_SSID_MAX + 1], ip[16];
    wifi_phase ph = wifi_get(ssid);
    pf("<tr><td>Wi-Fi</td><td>");
    if (ph == WIFI_UP) {
        ip_str(ip, sizeof(ip), wifi_ip());
        pe(ssid);
        pf(", %s", ip);
    } else if (ph == WIFI_JOINING) {
        pf("joining ");
        pe(ssid);
    } else {
        pf("off");
    }
    pf("</td></tr>");
}

static esp_err_t status_page(httpd_req_t *req, const char *msg)
{
    uistate us;
    uis_get(&us);
    pppserver_state ps;
    pppserver_status(&ps);
    bbs_state bs;
    bbs_status(&bs);
    storage_state ss;
    storage_status(&ss);

    page_start("Status", NULL, NAV_STATUS);
    note(msg);
    card(NULL);
    pf("<table class=\"kv\">");
    time_t now = time(NULL);
    struct tm tm;
    localtime_r(&now, &tm);
    if (tm.tm_year >= 2020 - 1900) {
        char t[32];
        strftime(t, sizeof(t), "%Y-%m-%d %H:%M", &tm);
        pf("<tr><td>Time</td><td>%s</td></tr>", t);
    }
    wifi_row();

    pf("<tr><td>Call</td><td>");
    if (bs.connected) {
        pf("BBS ");
        pe(bs.name);
    } else if (ps.line) {
        char ip[16];
        ip_str(ip, sizeof(ip), ps.peer_ip);
        pf("internet, PDA %s", ps.peer_ip ? ip : "connecting");
    } else if (us.call_active) {
        pf("dialling");
    } else {
        pf("none");
    }
    pf("</td></tr>");

    pf("<tr><td>IR</td><td>");
    if (us.linked) {
        pe(us.peer[0] ? us.peer : "a PDA");
        pf(", %lu bps", (unsigned long)us.baud);
    } else {
        pf("idle");
    }
    if (control_ir_speed() < 115200) {
        pf("<br>speed capped at %lu bps", (unsigned long)control_ir_speed());
    }
    hostlink_owner_t ho = hostlink_owner();
    if (ho.holder) {
        pf("<br>a computer has it, %s%s", irh_mode_name(ho.mode), us.syncing ? ", syncing" : "");
        if (ho.mode == IRH_MODE_RAW) {
            pf(", %lu bps", (unsigned long)us.baud);
        }
    }
    if (us.beaming) {
        pf("<br>sending ");
        pe(us.beam_name);
        pf(" %lu/%lu KB", (unsigned long)(us.beam_done / 1024), (unsigned long)(us.beam_total / 1024));
        if (us.beam_slower) {
            pf(", trying again slower");
        }
    }
    if (us.receiving) {
        pf("<br>getting ");
        pe(us.recv_name);
        pf(" %lu KB", (unsigned long)(us.recv_bytes / 1024));
    }
    pf("</td></tr>");

    pf("<tr><td>Drive</td><td>%s", ss.host_has ? "computer" : !ss.host ? "not plugged in"
                                   : ss.owned ? "Pollen" : "switching");
    if (ss.owned && !ss.available) {
        pf(", not formatted");
    }
    uint32_t kb = storage_free_kb();
    if (kb != UINT32_MAX) {
        pf("<br>%lu KB free", (unsigned long)kb);
        space_bar(kb, storage_total_kb());
    }
    pf("</td></tr>");
    pf("<tr><td>Last</td><td>");
    pe(us.last[0] ? us.last : "nothing yet");
    pf("</td></tr></table></div>");
    bool tls_on = tls_offload_on();
    card("Dial-up");
    pf("<p>TLS offload, for pMail: %s.</p><form method=\"post\" action=\"/tls\">", tls_on ? "on" : "off");
    token_field();
    pf("<input type=\"hidden\" name=\"v\" value=\"%s\"><input type=\"submit\" value=\"%s\"></form>",
       tls_on ? "off" : "on", tls_on ? "Turn off" : "Turn on");
    char names[PAIR_MAX][PAIR_ID_MAX + 1];
    int ndev = pair_names(names);
    bool plain = tls_plain_on();
    pf("<p>Unsecured TLS1 on port %d: %s.</p>", TLS_PORT, ndev && !plain ? "off" : "on");
    if (ndev) {
        pf("<form method=\"post\" action=\"/tls/plain\">");
        token_field();
        pf("<input type=\"hidden\" name=\"v\" value=\"%s\"><input type=\"submit\" value=\"%s\"></form>",
           plain ? "off" : "on", plain ? "Turn off" : "Turn on");
    }
    card_end();
    bool proxy = webproxy_on();
    card("Web proxy");
    pf("<p>Web proxy, for the PDA's browser: %s.</p><form method=\"post\" action=\"/proxy\">", proxy ? "on" : "off");
    token_field();
    pf("<input type=\"hidden\" name=\"v\" value=\"%s\"><input type=\"submit\" value=\"%s\"></form>",
       proxy ? "off" : "on", proxy ? "Turn off" : "Turn on");
    static const char *const pics[] = {"off", "grey", "colour"};
    static const char *const pic_names[] = {"Off", "Grey", "Colour"};
    int pic = webproxy_pictures();
    int picw = webproxy_picture_width();
    int page_kb = webproxy_page_kb();
    pf("<form method=\"post\" action=\"/proxy/set\">");
    token_field();
    pf("Pictures:<br><select name=\"p\">");
    for (int i = 0; i < 3; i++) {
        pf("<option value=\"%s\"%s>%s</option>", pics[i], i == pic ? " selected" : "", pic_names[i]);
    }
    pf("</select><br>Picture width:<br><select name=\"w\">");
    pf("<option value=\"160\"%s>160</option>", picw == 160 ? " selected" : "");
    pf("<option value=\"320\"%s>320</option>", picw == 320 ? " selected" : "");
    pf("</select><br>Page size:<br><select name=\"k\">");
    static const int kbs[] = {16, 30, 60};
    for (int i = 0; i < 3; i++) {
        pf("<option value=\"%d\"%s>%d KB</option>", kbs[i], kbs[i] == page_kb ? " selected" : "", kbs[i]);
    }
    bool wk = webproxy_wiki();
    pf("</select><br>Wikipedia mode:<br><select name=\"wk\">");
    pf("<option value=\"on\"%s>On</option>", wk ? " selected" : "");
    pf("<option value=\"off\"%s>Off</option>", wk ? "" : " selected");
    pf("</select><br><input type=\"submit\" value=\"Save\"></form>");
    pf("<p><a href=\"/go\">Open a web page</a></p>");
    card_end();
    irtcp_state its;
    irtcp_status(&its);
    card("IR host on Wi-Fi");
    pf("<p>IR host on Wi-Fi, for Frondly and Frond on a computer: %s.</p><form method=\"post\" action=\"/irhost\">",
       !its.on ? "off" : its.connected ? "on, a host is connected" : its.listening ? "on"
       : its.ready ? "on, waiting for Wi-Fi" : "on, making the key");
    token_field();
    pf("<input type=\"hidden\" name=\"v\" value=\"%s\"><input type=\"submit\" value=\"%s\"></form>",
       its.on ? "off" : "on", its.on ? "Turn off" : "Turn on");
    // The key and fingerprint only on the Wi-Fi side, behind the password.
    char irkey[IRK_KEY_LEN + 1], fp[IRK_FP_TEXT];
    if (!from_pda(req) && irtcp_key(irkey) && irtcp_fingerprint(fp)) {
        char ip[16] = "";
        uint32_t sta = wifi_ip();
        if (sta) {
            ip_str(ip, sizeof(ip), sta);
        }
        pf("<table class=\"kv\"><tr><td>Address</td><td>%s port %d</td></tr>"
           "<tr><td>IR key</td><td><code>%s</code></td></tr>"
           "<tr><td>SHA-256</td><td><code>%s</code></td></tr></table>",
           sta ? ip : "pollen.local", IRTCP_PORT, irkey, fp);
        pf("<form method=\"post\" action=\"/irhost/key\">");
        token_field();
        pf("<input type=\"submit\" value=\"New IR key\"></form>");
    }
    memset(irkey, 0, sizeof(irkey));
    card_end();
    card("Paired devices");
    if (ndev) {
        pf("<table class=\"list devs\">");
        for (int i = 0; i < ndev; i++) {
            pf("<tr><td>");
            pe(names[i]);
            pf("</td><td><form method=\"post\" action=\"/pair/ren\">");
            token_field();
            pf("<input type=\"hidden\" name=\"n\" value=\"");
            pe(names[i]);
            pf("\"><input type=\"text\" name=\"to\" size=\"10\" maxlength=\"%d\">"
               "<input type=\"submit\" value=\"Rename\"></form></td><td>"
               "<form method=\"post\" action=\"/pair/del\">", PAIR_ID_MAX);
            token_field();
            pf("<input type=\"hidden\" name=\"n\" value=\"");
            pe(names[i]);
            pf("\"><input type=\"submit\" value=\"Remove\"></form></td></tr>");
        }
        pf("</table>");
    } else {
        pf("<p>None. Pair one in Settings &gt; Paired devices on Pollen.</p>");
    }
    card_end();
    pf("<p class=\"mu\">From Wi-Fi: http://pollen.local<br>From the PDA: http://192.168.250.1</p>");
    return page_send(req, NULL);
}

static esp_err_t status_get(httpd_req_t *req)
{
    esp_err_t ret = ESP_OK;
    if (!allowed(req, &ret)) {
        return ret;
    }
    return status_page(req, NULL);
}

static esp_err_t tls_post_h(httpd_req_t *req)
{
    esp_err_t ret = ESP_OK;
    if (!changing_form(req, &ret)) {
        return ret;
    }
    char v[4];
    if (!web_form_get(mem->body, "v", v, sizeof(v)) || (strcmp(v, "on") && strcmp(v, "off"))) {
        return status_page(req, NULL);
    }
    bool on = strcmp(v, "on") == 0;
    if (!tls_offload_set(on)) {
        return status_page(req, "Couldn't save it.");
    }
    return status_page(req, on ? "TLS offload is on." : "TLS offload is off.");
}

static esp_err_t plain_post_h(httpd_req_t *req)
{
    esp_err_t ret = ESP_OK;
    if (!changing_form(req, &ret)) {
        return ret;
    }
    char v[4];
    if (!web_form_get(mem->body, "v", v, sizeof(v)) || (strcmp(v, "on") && strcmp(v, "off"))) {
        return status_page(req, NULL);
    }
    bool on = strcmp(v, "on") == 0;
    if (!tls_plain_set(on)) {
        return status_page(req, "Couldn't save it.");
    }
    return status_page(req, on ? "Unsecured TLS1 is on." : "Unsecured TLS1 is off.");
}

static esp_err_t proxy_post_h(httpd_req_t *req)
{
    esp_err_t ret = ESP_OK;
    if (!changing_form(req, &ret)) {
        return ret;
    }
    char v[4];
    if (!web_form_get(mem->body, "v", v, sizeof(v)) || (strcmp(v, "on") && strcmp(v, "off"))) {
        return status_page(req, NULL);
    }
    bool on = strcmp(v, "on") == 0;
    if (!webproxy_set(on)) {
        return status_page(req, "Couldn't save it.");
    }
    return status_page(req, on ? "Web proxy is on." : "Web proxy is off.");
}

// Pictures, picture width, page size and Wikipedia mode, all from one form.
static esp_err_t proxy_set_h(httpd_req_t *req)
{
    esp_err_t ret = ESP_OK;
    if (!changing_form(req, &ret)) {
        return ret;
    }
    char p[8], w[4], k[4], wk[4];
    int pic = -1;
    if (web_form_get(mem->body, "p", p, sizeof(p))) {
        pic = !strcmp(p, "off") ? WEBPROXY_PICTURES_OFF : !strcmp(p, "grey") ? WEBPROXY_PICTURES_GREY
              : !strcmp(p, "colour") ? WEBPROXY_PICTURES_COLOUR : -1;
    }
    if (pic < 0 || !web_form_get(mem->body, "w", w, sizeof(w)) || (strcmp(w, "160") && strcmp(w, "320")) ||
        !web_form_get(mem->body, "k", k, sizeof(k)) || (strcmp(k, "16") && strcmp(k, "30") && strcmp(k, "60"))) {
        return status_page(req, NULL);
    }
    bool ok = webproxy_set_pictures((webproxy_pictures_mode)pic);
    ok = webproxy_set_picture_width(atoi(w)) && ok;
    ok = webproxy_set_page_kb(atoi(k)) && ok;
    if (web_form_get(mem->body, "wk", wk, sizeof(wk)) && (!strcmp(wk, "on") || !strcmp(wk, "off"))) {
        ok = webproxy_set_wiki(!strcmp(wk, "on")) && ok;
    }
    return status_page(req, ok ? "Web proxy settings saved." : "Couldn't save it.");
}

static esp_err_t irhost_post_h(httpd_req_t *req)
{
    esp_err_t ret = ESP_OK;
    if (!changing_form(req, &ret)) {
        return ret;
    }
    char v[4];
    if (!web_form_get(mem->body, "v", v, sizeof(v)) || (strcmp(v, "on") && strcmp(v, "off"))) {
        return status_page(req, NULL);
    }
    bool on = strcmp(v, "on") == 0;
    if (!irtcp_set(on)) {
        return status_page(req, "Couldn't save it.");
    }
    return status_page(req, on ? "IR host on Wi-Fi is on." : "IR host on Wi-Fi is off.");
}

// A new IR key, from the Wi-Fi side only.
static esp_err_t irhost_key_h(httpd_req_t *req)
{
    esp_err_t ret = ESP_OK;
    if (!changing_form(req, &ret)) {
        return ret;
    }
    if (from_pda(req)) {
        return status_page(req, NULL);
    }
    if (!irtcp_key_new()) {
        return status_page(req, "Couldn't make a new key.");
    }
    // The key task saves it; wait for it so the page shows the new one.
    for (int i = 0; i < 50; i++) {
        irtcp_state st;
        irtcp_status(&st);
        if (!st.making) {
            break;
        }
        vTaskDelay(pdMS_TO_TICKS(20));
    }
    return status_page(req, "New IR key made.");
}

// The answer to a change to paired devices.
static esp_err_t pair_done(httpd_req_t *req, pair_result r, const char *done)
{
    if (r == PAIR_OK) {
        return status_page(req, done);
    }
    char m[64];
    snprintf(m, sizeof(m), "Not done: %s.", pairlist_result_text(r));
    return status_page(req, m);
}

static esp_err_t pair_del_h(httpd_req_t *req)
{
    esp_err_t ret = ESP_OK;
    if (!changing_form(req, &ret)) {
        return ret;
    }
    char n[PAIR_ID_MAX + 1];
    if (!web_form_get(mem->body, "n", n, sizeof(n))) {
        return pair_done(req, PAIR_MISSING, NULL);
    }
    return pair_done(req, pair_forget(n), "Removed.");
}

static esp_err_t pair_ren_h(httpd_req_t *req)
{
    esp_err_t ret = ESP_OK;
    if (!changing_form(req, &ret)) {
        return ret;
    }
    char n[PAIR_ID_MAX + 1], to[PAIR_ID_MAX + 2];
    if (!web_form_get(mem->body, "n", n, sizeof(n))) {
        return pair_done(req, PAIR_MISSING, NULL);
    }
    if (!web_form_get(mem->body, "to", to, sizeof(to))) {
        return pair_done(req, PAIR_BADNAME, NULL);
    }
    return pair_done(req, pair_rename(n, to), "Renamed.");
}

// --- Wi-Fi ---

static esp_err_t wifi_page(httpd_req_t *req, const char *msg)
{
    const char *refresh = NULL;
    wifi_scan_state sc = wifi_scan_state_get();
    wifi_fail why = WIFI_FAIL_NONE;
    wifi_try_state ts = try_ssid[0] ? wifi_try_get(&why) : WIFI_TRY_NONE;
    if (sc == WIFI_SCAN_RUNNING || ts == WIFI_TRY_RUNNING) {
        refresh = "/wifi";
    }
    page_start("Wi-Fi", refresh, NAV_WIFI);
    note(msg);
    card(NULL);
    pf("<table class=\"kv\">");
    wifi_row();
    char saved[WIFI_SSID_MAX + 1];
    wifi_saved_ssid(saved);
    pf("<tr><td>Saved</td><td>");
    pe(saved[0] ? saved : "none");
    pf("</td></tr></table>");

    if (ts == WIFI_TRY_RUNNING) {
        pf("<p>Joining ");
        pe(try_ssid);
        pf("... this page reloads.</p>");
    } else if (ts == WIFI_TRY_OK) {
        pf("<p>Joined ");
        pe(try_ssid);
        pf(" and saved it.</p>");
    } else if (ts == WIFI_TRY_FAILED) {
        pf("<p>Couldn't join ");
        pe(try_ssid);
        pf(": %s. Back on the saved network.</p>", fail_text(why));
    }
    if (saved[0]) {
        pf("<form method=\"post\" action=\"/wifi/forget\">");
        token_field();
        pf("<input type=\"submit\" value=\"Forget ");
        pe(saved);
        pf("\"></form>");
    }
    card_end();

    card("Networks");
    if (sc == WIFI_SCAN_RUNNING) {
        pf("<p>Scanning... this page reloads.</p>");
    } else {
        int n = 0;
        if (sc == WIFI_SCAN_DONE) {
            n = wifi_scan_results(mem->nets, WIFI_SCAN_MAX);
            n = ui_nets_tidy(mem->nets, n);
        } else if (sc == WIFI_SCAN_FAILED) {
            pf("<p>The scan failed.</p>");
        }
        pf("<form method=\"post\" action=\"/wifi/join\">");
        token_field();
        if (n) {
            pf("<table class=\"list\">");
            for (int i = 0; i < n; i++) {
                char bars[8];
                ui_fmt_bars(bars, sizeof(bars), mem->nets[i].rssi);
                pf("<tr><td><label><input type=\"radio\" name=\"s\" value=\"");
                pe(mem->nets[i].ssid);
                pf("\"%s>", i == 0 ? " checked" : "");
                pe(mem->nets[i].ssid);
                pf("</label></td><td><tt>%s</tt>%s</td></tr>", bars, mem->nets[i].secured ? " *" : "");
            }
            pf("</table><p class=\"mu\">* needs a password</p>");
        }
        pf("Other network:<br><input type=\"text\" name=\"o\" size=\"16\" maxlength=\"32\"><br>"
           "Password:<br><input type=\"password\" name=\"p\" size=\"16\" maxlength=\"64\"><br>"
           "<input type=\"submit\" value=\"Join\"></form>");
        pf("<form method=\"post\" action=\"/wifi/scan\">");
        token_field();
        pf("<input type=\"submit\" value=\"%s\"></form>", n ? "Scan again" : "Scan");
    }
    card_end();
    return page_send(req, NULL);
}

static esp_err_t wifi_get_h(httpd_req_t *req)
{
    esp_err_t ret = ESP_OK;
    if (!allowed(req, &ret)) {
        return ret;
    }
    return wifi_page(req, NULL);
}

static esp_err_t wifi_scan_h(httpd_req_t *req)
{
    esp_err_t ret = ESP_OK;
    if (!changing_form(req, &ret)) {
        return ret;
    }
    wifi_scan_start();
    return wifi_page(req, NULL);
}

static esp_err_t wifi_join_h(httpd_req_t *req)
{
    esp_err_t ret = ESP_OK;
    if (!changing_form(req, &ret)) {
        wipe_body();
        return ret;
    }
    char ssid[WIFI_SSID_MAX + 1], pass[WIFI_PASS_MAX + 1];
    const char *msg = NULL;
    bool ok_ssid = web_form_get(mem->body, "o", ssid, sizeof(ssid)) && ssid[0];
    if (!ok_ssid) {
        ok_ssid = web_form_get(mem->body, "s", ssid, sizeof(ssid)) && ssid[0];
    }
    if (!web_form_get(mem->body, "p", pass, sizeof(pass))) {
        pass[0] = 0;
        msg = "A password is 8 to 63 characters, or 64 hex digits.";
    } else if (!ok_ssid) {
        msg = "Pick a network or type its name.";
    } else if (!wifi_try(ssid, pass)) {
        msg = "That password won't do: 8 to 63 characters, or 64 hex digits (empty for an open network).";
    } else {
        snprintf(try_ssid, sizeof(try_ssid), "%s", ssid);
        ESP_LOGI(TAG, "trying Wi-Fi \"%s\"", ssid);
        msg = "Joining. If you're on Wi-Fi this page may lose Pollen until it's back.";
    }
    memset(pass, 0, sizeof(pass));
    wipe_body();
    return wifi_page(req, msg);
}

static esp_err_t wifi_forget_h(httpd_req_t *req)
{
    esp_err_t ret = ESP_OK;
    if (!changing_form(req, &ret)) {
        return ret;
    }
    wifi_forget();
    try_ssid[0] = 0;
    ESP_LOGI(TAG, "Wi-Fi forgotten");
    return wifi_page(req, "Wi-Fi forgotten.");
}

// --- Time zone ---

static esp_err_t tz_page(httpd_req_t *req, const char *msg)
{
    char cur[TZ_MAX + 1];
    tz_copy(cur, sizeof(cur));
    page_start("Time zone", NULL, NAV_TZ);
    note(msg);
    card(NULL);
    pf("<form method=\"post\" action=\"/tz\">");
    token_field();
    pf("POSIX TZ:<br><input type=\"text\" name=\"z\" size=\"20\" maxlength=\"%d\" value=\"", TZ_MAX);
    pe(cur);
    pf("\"><br>or:<br><select name=\"x\"><option value=\"\">(as typed)</option>");
    for (int i = 0; i < tz_zone_count; i++) {
        pf("<option value=\"%s\">%s</option>", tz_zones[i].posix, tz_zones[i].name);
    }
    pf("</select><br><input type=\"submit\" value=\"Set\"></form></div>");
    card("Zones");
    pf("<table class=\"kv\">");
    for (int i = 0; i < tz_zone_count; i++) {
        pf("<tr><td>%s</td><td>%s</td></tr>", tz_zones[i].name, tz_zones[i].posix);
    }
    pf("</table></div>");
    return page_send(req, NULL);
}

static esp_err_t tz_get_h(httpd_req_t *req)
{
    esp_err_t ret = ESP_OK;
    if (!allowed(req, &ret)) {
        return ret;
    }
    return tz_page(req, NULL);
}

static esp_err_t tz_post_h(httpd_req_t *req)
{
    esp_err_t ret = ESP_OK;
    if (!changing_form(req, &ret)) {
        return ret;
    }
    char z[TZ_MAX + 1];
    if ((!web_form_get(mem->body, "x", z, sizeof(z)) || !z[0]) &&
        !web_form_get(mem->body, "z", z, sizeof(z))) {
        z[0] = 0;
    }
    if (!tz_set(z)) {
        return tz_page(req, "A time zone is 1 to 63 characters with no spaces.");
    }
    ESP_LOGI(TAG, "time zone %s", z);
    return tz_page(req, "Time zone set.");
}

// --- Phone book ---

static esp_err_t phone_page(httpd_req_t *req, const char *msg)
{
    phonefile_cached(&mem->pb);
    page_start("Phone book", NULL, NAV_PHONE);
    note(msg);
    card(NULL);
    if (mem->pb.count) {
        pf("<table class=\"list pb\">");
        for (int i = 0; i < mem->pb.count; i++) {
            const phonebook_entry *e = &mem->pb.e[i];
            pf("<tr><td>");
            pe(e->number);
            pf("</td><td>");
            pe(e->name);
            pf("<br><small>");
            pe(e->host);
            pf(":%u%s</small></td><td><form method=\"post\" action=\"/phone/del\">", (unsigned)e->port,
               e->raw ? " raw" : "");
            token_field();
            pf("<input type=\"hidden\" name=\"n\" value=\"");
            pe(e->number);
            pf("\"><input type=\"submit\" value=\"Delete\"></form></td></tr>");
        }
        pf("</table>");
    } else {
        pf("<p>No entries.</p>");
    }
    pf("<p>Other numbers %s.</p><form method=\"post\" action=\"/phone/strict\">",
       mem->pb.strict ? "answer NO CARRIER" : "go to the internet");
    token_field();
    pf("<input type=\"hidden\" name=\"v\" value=\"%s\"><input type=\"submit\" value=\"%s\"></form>",
       mem->pb.strict ? "off" : "on", mem->pb.strict ? "Send them to the internet" : "Refuse them");
    card_end();
    card("Add");
    pf("<form method=\"post\" action=\"/phone/add\">");
    token_field();
    pf("Number:<br><input type=\"text\" name=\"n\" size=\"16\" maxlength=\"%d\"><br>"
       "Host:port:<br><input type=\"text\" name=\"h\" size=\"16\" maxlength=\"%d\"><br>"
       "Name:<br><input type=\"text\" name=\"m\" size=\"16\" maxlength=\"%d\"><br>"
       "<label><input type=\"checkbox\" name=\"r\" value=\"1\"> Raw, no Telnet</label><br>"
       "<input type=\"submit\" value=\"Add\"></form></div>",
       PHONEBOOK_NUMBER - 1, PHONEBOOK_HOST + 5, PHONEBOOK_NAME - 1);
    return page_send(req, NULL);
}

static esp_err_t phone_get_h(httpd_req_t *req)
{
    esp_err_t ret = ESP_OK;
    if (!allowed(req, &ret)) {
        return ret;
    }
    return phone_page(req, NULL);
}

static bool one_word(const char *s)
{
    if (!*s) {
        return false;
    }
    for (; *s; s++) {
        if ((unsigned char)*s <= ' ' || *s == 0x7f) {
            return false;
        }
    }
    return true;
}

static bool printable(const char *s)
{
    for (; *s; s++) {
        if ((unsigned char)*s < ' ' || *s == 0x7f) {
            return false;
        }
    }
    return true;
}

// phonefile_change with the drive held for at most DRIVE_WAIT_MS.
static esp_err_t phone_change(httpd_req_t *req, const char *del, const char *add, int strict,
                              const char *done)
{
    esp_err_t ret = ESP_OK;
    if (!take_drive(req, &ret)) {
        return ret;
    }
    int removed = 0;
    phonefile_result r = phonefile_change(del, add, strict, &removed);
    drop_drive();
    if (r != PHONEFILE_OK) {
        char m[80];
        snprintf(m, sizeof(m), "Not saved: %s.", phonefile_error(r));
        return phone_page(req, m);
    }
    if (del && !add && !removed) {
        return phone_page(req, "No entry with that number.");
    }
    return phone_page(req, add && removed ? "Replaced." : done);
}

static esp_err_t phone_add_h(httpd_req_t *req)
{
    esp_err_t ret = ESP_OK;
    if (!changing_form(req, &ret)) {
        return ret;
    }
    char num[PHONEBOOK_NUMBER], host[PHONEBOOK_HOST + 8], name[PHONEBOOK_NAME], raw[4];
    bool ok = web_form_get(mem->body, "n", num, sizeof(num)) && one_word(num) &&
              web_form_get(mem->body, "h", host, sizeof(host)) && one_word(host);
    if (!web_form_get(mem->body, "m", name, sizeof(name)) || !printable(name)) {
        name[0] = 0;
    }
    bool is_raw = web_form_get(mem->body, "r", raw, sizeof(raw)) && raw[0];
    char line[PHONEBOOK_NUMBER + PHONEBOOK_HOST + PHONEBOOK_NAME + 16];
    phonebook_entry e;
    if (ok) {
        snprintf(line, sizeof(line), "%s %s%s %s", num, host, is_raw ? " raw" : "", name);
        ok = phonebook_parse_line(line, strlen(line), &e);
    }
    if (!ok) {
        return phone_page(req, "That isn't an entry: a number with digits, and a host with no spaces.");
    }
    phonebook_format(&e, line, sizeof(line));
    return phone_change(req, e.number, line, -1, "Added.");
}

static esp_err_t phone_del_h(httpd_req_t *req)
{
    esp_err_t ret = ESP_OK;
    if (!changing_form(req, &ret)) {
        return ret;
    }
    char num[PHONEBOOK_NUMBER];
    if (!web_form_get(mem->body, "n", num, sizeof(num)) || !one_word(num)) {
        return phone_page(req, "No entry with that number.");
    }
    return phone_change(req, num, NULL, -1, "Deleted.");
}

static esp_err_t phone_strict_h(httpd_req_t *req)
{
    esp_err_t ret = ESP_OK;
    if (!changing_form(req, &ret)) {
        return ret;
    }
    char v[4];
    if (!web_form_get(mem->body, "v", v, sizeof(v)) || (strcmp(v, "on") && strcmp(v, "off"))) {
        return phone_page(req, NULL);
    }
    bool on = strcmp(v, "on") == 0;
    return phone_change(req, NULL, NULL, on, on ? "Other numbers now answer NO CARRIER." :
                                                  "Other numbers now go to the internet.");
}

// --- Files ---

static void list_folder(const char *dir, const char *d, const char *title)
{
    card(title);
    DIR *dp = opendir(dir);
    if (!dp) {
        pf("<p>Can't open it.</p></div>");
        return;
    }
    int n = 0;
    struct dirent *de;
    while ((de = readdir(dp)) && !pfull) {
        if (!web_name_ok(de->d_name)) {
            continue;
        }
        struct stat st;
        snprintf(mem->path2, sizeof(mem->path2), "%s/%s", dir, de->d_name);
        if (stat(mem->path2, &st) != 0 || !S_ISREG(st.st_mode)) {
            continue;
        }
        if (!n) {
            pf("<table class=\"list files\">");
        }
        n++;
        char sz[16], date[20] = "";
        ui_fmt_size(sz, sizeof(sz), (uint32_t)st.st_size);
        struct tm tm;
        localtime_r(&st.st_mtime, &tm);
        if (tm.tm_year >= 1990 - 1900) {
            strftime(date, sizeof(date), "%Y-%m-%d %H:%M", &tm);
        }
        pf("<tr><td><a href=\"/get?d=%s&amp;n=", d);
        pu(de->d_name);
        pf("\">");
        pe(de->d_name);
        pf("</a></td><td>%s</td><td>%s</td><td><a href=\"/del?d=%s&amp;n=", sz, date, d);
        pu(de->d_name);
        pf("\">Delete</a></td></tr>");
    }
    closedir(dp);
    pf(n ? "</table></div>" : "<p>Empty.</p></div>");
}

// The folder rel on the flash drive ("" for its root): folders link to
// themselves, files to a download and a copy to the outbox.
static void list_drive(const char *rel)
{
    pf("<div class=\"card\"><h4>Flash drive");
    if (rel[0]) {
        pf(": ");
        pe(rel);
    }
    pf("</h4>");
    if (!usbhost_acquire()) {
        pf(usbhost_get_state() == USBHOST_UNREADABLE ? "<p>Can't read the drive (FAT32 or exFAT only).</p></div>"
           : "<p>No drive plugged in.</p></div>");
        return;
    }
    snprintf(mem->path, sizeof(mem->path), USBHOST_BASE "/%s", rel);
    DIR *dp = opendir(mem->path);
    if (!dp) {
        usbhost_release();
        pf("<p>Can't open it.</p></div>");
        return;
    }
    if (rel[0]) {
        // Up a folder.
        char up[WEB_NAME_MAX];
        snprintf(up, sizeof(up), "%s", rel);
        upath_up(up);
        pf("<p><a href=\"/files?u=");
        pu(up);
        pf("\">Up</a></p>");
    }
    int n = 0;
    struct dirent *de;
    char sub[WEB_NAME_MAX];
    while ((de = readdir(dp)) && !pfull) {
        if (udrive_hidden(de->d_name) || !upath_join(sub, sizeof(sub), rel, de->d_name) ||
            !drive_rel_ok(sub)) {
            continue;
        }
        if (de->d_type == DT_DIR) {
            if (!n++) {
                pf("<table class=\"list drive\">");
            }
            pf("<tr><td><a href=\"/files?u=");
            pu(sub);
            pf("\">");
            pe(de->d_name);
            pf("/</a></td><td></td><td></td></tr>");
            continue;
        }
        struct stat st;
        snprintf(mem->path2, sizeof(mem->path2), USBHOST_BASE "/%s", sub);
        if (stat(mem->path2, &st) != 0 || !S_ISREG(st.st_mode)) {
            continue;
        }
        if (!n++) {
            pf("<table class=\"list drive\">");
        }
        char sz[16];
        ui_fmt_size(sz, sizeof(sz), (uint64_t)(uint32_t)st.st_size);
        pf("<tr><td><a href=\"/get?d=usb&amp;n=");
        pu(sub);
        pf("\">");
        pe(de->d_name);
        pf("</a></td><td>%s</td><td><a href=\"/cpy?n=", sz);
        pu(sub);
        pf("\">To outbox</a></td></tr>");
    }
    closedir(dp);
    usbhost_release();
    pf(n ? "</table>" : "<p>Empty.</p>");
    uint32_t kb = usbhost_free_kb();
    if (kb != UINT32_MAX) {
        char sz[16];
        ui_fmt_size(sz, sizeof(sz), (uint64_t)kb * 1024);
        pf("<p class=\"mu\">%s free on the drive", sz);
        space_bar(kb, usbhost_total_kb());
        pf("</p>");
    }
    card_end();
}

static esp_err_t files_page_in(httpd_req_t *req, const char *msg, const char *drive_rel)
{
    esp_err_t ret = ESP_OK;
    if (!take_drive(req, &ret)) {
        return ret;
    }
    page_start("Files", NULL, NAV_FILES);
    note(msg);
    list_folder(STORAGE_INBOX, "in", "Inbox");
    list_folder(STORAGE_OUTBOX, "out", "Outbox");
    drop_drive();
    if (usbhost_mode() == USB_MODE_DRIVE) {
        list_drive(drive_rel);
    }
    card("Upload to the outbox");
    pf("<form method=\"post\" action=\"/up\" enctype=\"multipart/form-data\">");
    token_field();
    pf("<input type=\"file\" name=\"f\"><br><input type=\"submit\" value=\"Upload\"></form>");
    uint32_t kb = storage_free_kb();
    if (kb != UINT32_MAX) {
        pf("<p class=\"mu\">%lu KB free", (unsigned long)kb);
        space_bar(kb, storage_total_kb());
        pf("</p>");
    }
    card_end();
    return page_send(req, NULL);
}

static esp_err_t files_page(httpd_req_t *req, const char *msg)
{
    return files_page_in(req, msg, "");
}

static esp_err_t files_get_h(httpd_req_t *req)
{
    esp_err_t ret = ESP_OK;
    if (!allowed(req, &ret)) {
        return ret;
    }
    // u: a folder on the flash drive to show.
    char rel[WEB_NAME_MAX] = "";
    if (httpd_req_get_url_query_str(req, mem->query, QUERY_MAX) != ESP_OK ||
        !web_form_get(mem->query, "u", rel, sizeof(rel)) || !upath_ok(rel)) {
        rel[0] = 0;
    }
    return files_page_in(req, NULL, rel);
}

// Sends all of buf on the request's socket.
static bool send_all(httpd_req_t *req, const char *buf, size_t n)
{
    int timeouts = 0;
    while (n) {
        int s = httpd_send(req, buf, n);
        if (s == HTTPD_SOCK_ERR_TIMEOUT && ++timeouts < 3) {
            continue;
        }
        if (s <= 0) {
            return false;
        }
        timeouts = 0;
        buf += s;
        n -= (size_t)s;
    }
    return true;
}

static esp_err_t get_h(httpd_req_t *req)
{
    esp_err_t ret = ESP_OK;
    if (!allowed(req, &ret)) {
        return ret;
    }
    char name[WEB_NAME_MAX];
    if (httpd_req_get_url_query_str(req, mem->query, QUERY_MAX) != ESP_OK) {
        mem->query[0] = 0;
    }
    if (!file_arg(req, mem->query, name, &ret)) {
        return ret;
    }
    // From the flash drive with a hold on it, else holding Pollen's drive.
    bool usb = strncmp(mem->path, USBHOST_BASE "/", sizeof(USBHOST_BASE)) == 0;
    if (usb && !usbhost_acquire()) {
        return message_page(req, "404 Not Found", "No drive", "The flash drive isn't plugged in.", "/files");
    }
    if (!usb && !take_drive(req, &ret)) {
        return ret;
    }
    struct stat st;
    FILE *fp = NULL;
    if (stat(mem->path, &st) == 0 && S_ISREG(st.st_mode)) {
        fp = fopen(mem->path, "rb");
    }
    if (fp && usb) {
        // IO_SIZE reads straight through (usbhost.h).
        setvbuf(fp, NULL, _IONBF, 0);
    }
    if (!fp) {
        if (usb) {
            usbhost_release();
        } else {
            drop_drive();
        }
        return message_page(req, "404 Not Found", "No such file", "That file isn't there any more.", "/files");
    }
    if (usb) {
        // The name in the header is the file's own, not its folders.
        const char *slash = strrchr(name, '/');
        if (slash) {
            memmove(name, slash + 1, strlen(slash + 1) + 1);
        }
    }
    // The name goes in the header only if it's plain ASCII.
    bool plain = true;
    for (const char *p = name; *p; p++) {
        if (*p < ' ' || *p > '~' || *p == '"' || *p == '\\') {
            plain = false;
        }
    }
    int n = snprintf((char *)mem->io, IO_SIZE,
                     "HTTP/1.1 200 OK\r\nContent-Type: application/octet-stream\r\n"
                     "Content-Length: %ld\r\nCache-Control: no-cache\r\n"
                     "Content-Disposition: attachment%s%s%s\r\n\r\n",
                     (long)st.st_size, plain ? "; filename=\"" : "", plain ? name : "", plain ? "\"" : "");
    bool ok = send_all(req, (const char *)mem->io, (size_t)n);
    long left = st.st_size;
    while (ok && left > 0) {
        size_t r = fread(mem->io, 1, IO_SIZE, fp);
        if (r == 0) {
            ok = false;
            break;
        }
        ok = send_all(req, (const char *)mem->io, r);
        left -= (long)r;
    }
    fclose(fp);
    if (usb) {
        usbhost_release();
    } else {
        drop_drive();
    }
    ESP_LOGI(TAG, "download %s: %s", mem->path, ok ? "ok" : "stopped");
    // A short or broken reply can't be finished, so the connection goes.
    return ok ? ESP_OK : ESP_FAIL;
}

static esp_err_t del_get_h(httpd_req_t *req)
{
    esp_err_t ret = ESP_OK;
    if (!allowed(req, &ret)) {
        return ret;
    }
    char name[WEB_NAME_MAX], d[8];
    if (httpd_req_get_url_query_str(req, mem->query, QUERY_MAX) != ESP_OK) {
        mem->query[0] = 0;
    }
    if (!file_arg(req, mem->query, name, &ret)) {
        return ret;
    }
    web_form_get(mem->query, "d", d, sizeof(d));
    if (!folder_path(d)) {
        return message_page(req, "400 Bad Request", "No such file", "Files on the flash drive can't be deleted here.", "/files");
    }
    page_start("Delete", NULL, NAV_FILES);
    card(NULL);
    pf("<p>Delete ");
    pe(name);
    pf(" from the %s?</p><form method=\"post\" action=\"/del\">", strcmp(d, "in") == 0 ? "inbox" : "outbox");
    token_field();
    pf("<input type=\"hidden\" name=\"d\" value=\"%s\"><input type=\"hidden\" name=\"n\" value=\"",
       strcmp(d, "in") == 0 ? "in" : "out");
    pe(name);
    pf("\"><input type=\"submit\" value=\"Delete\"></form><p><a href=\"/files\">Cancel</a></p></div>");
    return page_send(req, NULL);
}

static esp_err_t del_post_h(httpd_req_t *req)
{
    esp_err_t ret = ESP_OK;
    if (!changing_form(req, &ret)) {
        return ret;
    }
    char name[WEB_NAME_MAX], d[8] = "";
    web_form_get(mem->body, "d", d, sizeof(d));
    if (!folder_path(d)) {
        return message_page(req, "400 Bad Request", "No such file", "Files on the flash drive can't be deleted here.", "/files");
    }
    if (!file_arg(req, mem->body, name, &ret) || !take_drive(req, &ret)) {
        return ret;
    }
    bool ok = unlink(mem->path) == 0;
    if (ok) {
        storage_refresh_free();
    }
    drop_drive();
    ESP_LOGI(TAG, "delete %s: %s", mem->path, ok ? "ok" : strerror(errno));
    return files_page(req, ok ? "Deleted." : "Couldn't delete it.");
}

// --- Copy from the flash drive ---

// n: a file on the drive. Asks first, as a changing form.
static esp_err_t cpy_get_h(httpd_req_t *req)
{
    esp_err_t ret = ESP_OK;
    if (!allowed(req, &ret)) {
        return ret;
    }
    char name[WEB_NAME_MAX];
    if (httpd_req_get_url_query_str(req, mem->query, QUERY_MAX) != ESP_OK ||
        !web_form_get(mem->query, "n", name, sizeof(name)) || !drive_rel_ok(name)) {
        return message_page(req, "400 Bad Request", "No such file", "That isn't a file on the drive.", "/files");
    }
    page_start("Copy", NULL, NAV_FILES);
    card(NULL);
    pf("<p>Copy ");
    pe(name);
    pf(" from the flash drive to the outbox?</p><form method=\"post\" action=\"/cpy\">");
    token_field();
    pf("<input type=\"hidden\" name=\"n\" value=\"");
    pe(name);
    pf("\"><input type=\"submit\" value=\"Copy\"></form><p><a href=\"/files\">Cancel</a></p></div>");
    return page_send(req, NULL);
}

static esp_err_t cpy_post_h(httpd_req_t *req)
{
    esp_err_t ret = ESP_OK;
    if (!changing_form(req, &ret)) {
        return ret;
    }
    char name[WEB_NAME_MAX], made[WEB_NAME_MAX];
    if (!web_form_get(mem->body, "n", name, sizeof(name)) || !drive_rel_ok(name)) {
        return message_page(req, "400 Bad Request", "No such file", "That isn't a file on the drive.", "/files");
    }
    snprintf(mem->path2, sizeof(mem->path2), USBHOST_BASE "/%s", name);
    if (!take_drive(req, &ret)) {
        return ret;
    }
    bool ok = false;
    if (usbhost_acquire()) {
        ok = usbhost_copy(mem->path2, STORAGE_OUTBOX, made, sizeof(made));
        usbhost_release();
        storage_refresh_free();
    }
    drop_drive();
    return files_page(req, ok ? "Copied to the outbox." : "Couldn't copy it.");
}

// --- Upload ---

// Write buffer for an upload, in PSRAM, so FatFs gets long writes.
#define UP_VBUF_SIZE (64 * 1024)

typedef struct {
    FILE *fp;
    char *vbuf;         // the FILE's buffer, freed after fclose
    bool in_token, in_file, token_ok, done;
    char tok[sizeof(token)];
    size_t tok_len;
    char name[WEB_NAME_MAX];
    uint32_t size;
    const char *err;
} upload;

static bool up_begin(void *user, const char *field, const char *filename)
{
    upload *u = user;
    u->in_token = strcmp(field, "t") == 0 && !filename;
    u->in_file = false;
    if (u->in_token) {
        u->tok_len = 0;
        return true;
    }
    if (!filename || strcmp(field, "f") != 0 || u->done || u->fp) {
        return true;    // other fields are skipped
    }
    if (!u->token_ok) {
        u->err = "That form is from before Pollen restarted. Open the page again and retry.";
        return false;
    }
    if (!filename[0]) {
        u->err = "Pick a file first.";
        return false;
    }
    if (!web_upload_name(filename, u->name, sizeof(u->name), NAME_UNITS)) {
        u->err = "That file name can't be used.";
        return false;
    }
    u->fp = fopen(STORAGE_UPLOAD_TEMP, "wb");
    if (!u->fp) {
        u->err = "Couldn't write to the drive.";
        return false;
    }
    if (!u->vbuf) {
        u->vbuf = heap_caps_malloc(UP_VBUF_SIZE, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    }
    if (u->vbuf) {
        setvbuf(u->fp, u->vbuf, _IOFBF, UP_VBUF_SIZE);
    }
    u->in_file = true;
    u->size = 0;
    return true;
}

static bool up_data(void *user, const uint8_t *data, size_t n)
{
    upload *u = user;
    if (u->in_token) {
        if (u->tok_len + n >= sizeof(u->tok)) {
            u->in_token = false;   // too long: never matches
            return true;
        }
        memcpy(u->tok + u->tok_len, data, n);
        u->tok_len += n;
        return true;
    }
    if (u->in_file) {
        if (fwrite(data, 1, n, u->fp) != n) {
            u->err = "The drive is full.";
            return false;
        }
        u->size += (uint32_t)n;
    }
    return true;
}

static bool up_end(void *user)
{
    upload *u = user;
    if (u->in_token) {
        u->tok[u->tok_len] = 0;
        u->token_ok = web_same(u->tok, token);
        u->in_token = false;
    }
    if (u->in_file) {
        u->in_file = false;
        bool ok = fclose(u->fp) == 0;
        u->fp = NULL;
        if (!ok) {
            u->err = "The drive is full.";
            return false;
        }
        u->done = true;
    }
    return true;
}

static const web_mp_ops up_ops = {up_begin, up_data, up_end};

// outbox/name, or outbox/base-N.ext if that's taken, in mem->path.
static bool outbox_path(const char *name)
{
    struct stat st;
    snprintf(mem->path, sizeof(mem->path), STORAGE_OUTBOX "/%s", name);
    if (stat(mem->path, &st) != 0) {
        return true;
    }
    const char *dot = strrchr(name, '.');
    size_t base = dot && dot != name ? (size_t)(dot - name) : strlen(name);
    for (int i = 1; i < 1000; i++) {
        snprintf(mem->path, sizeof(mem->path), STORAGE_OUTBOX "/%.*s-%d%s", (int)base, name, i, name + base);
        if (stat(mem->path, &st) != 0) {
            return true;
        }
    }
    return false;
}

static esp_err_t up_h(httpd_req_t *req)
{
    esp_err_t ret = ESP_OK;
    if (!allowed(req, &ret)) {
        return ret;
    }
    size_t left = req->content_len;
    char ctype[128];
    if (httpd_req_get_hdr_value_str(req, "Content-Type", ctype, sizeof(ctype)) != ESP_OK) {
        ctype[0] = 0;
    }
    static upload u;
    memset(&u, 0, sizeof(u));
    if (!web_mp_init(&mem->mp, ctype, &up_ops, &u)) {
        ret = files_page(req, "That upload didn't come as a file form.");
        return left > DRAIN_MAX ? ESP_FAIL : ret;
    }
    if (!take_drive(req, &ret)) {
        return left > DRAIN_MAX ? ESP_FAIL : ret;
    }
    uint64_t total = 0, free_bytes = 0;
    esp_vfs_fat_info(STORAGE_BASE, &total, &free_bytes);
    web_mp_result r = WEB_MP_MORE;
    if (left > free_bytes) {
        u.err = "There isn't room for that file.";
        r = WEB_MP_ERROR;
    }
    int64_t t0 = esp_timer_get_time();
    int timeouts = 0;
    while (r == WEB_MP_MORE && left) {
        int n = httpd_req_recv(req, (char *)mem->io, left < IO_SIZE ? left : IO_SIZE);
        if (n == HTTPD_SOCK_ERR_TIMEOUT && ++timeouts < 3) {
            continue;
        }
        if (n <= 0) {
            u.err = "The upload stopped.";
            r = WEB_MP_ERROR;
            break;
        }
        timeouts = 0;
        left -= (size_t)n;
        r = web_mp_feed(&mem->mp, mem->io, (size_t)n);
    }
    if (u.fp) {
        fclose(u.fp);
        u.fp = NULL;
    }
    free(u.vbuf);
    u.vbuf = NULL;
    bool ok = u.done && !u.err;
    if (ok && !(outbox_path(u.name) && rename(STORAGE_UPLOAD_TEMP, mem->path) == 0)) {
        u.err = "Couldn't save it.";
        ok = false;
    }
    if (!ok) {
        unlink(STORAGE_UPLOAD_TEMP);
        if (!u.err) {
            u.err = u.token_ok ? "No file came with the form." :
                                 "That form is from before Pollen restarted. Open the page again and retry.";
        }
    }
    storage_refresh_free();
    drop_drive();
    char msg[WEB_NAME_MAX + 40];
    if (ok) {
        uint32_t ms = (uint32_t)((esp_timer_get_time() - t0) / 1000);
        ESP_LOGI(TAG, "upload %s, %lu bytes, %lu ms, %lu KB/s", mem->path, (unsigned long)u.size,
                 (unsigned long)ms, (unsigned long)(ms ? (uint64_t)u.size * 1000 / 1024 / ms : 0));
        snprintf(msg, sizeof(msg), "Saved %s, %lu bytes.", mem->path + sizeof(STORAGE_OUTBOX),
                 (unsigned long)u.size);
    } else {
        ESP_LOGW(TAG, "upload failed: %s", u.err);
        snprintf(msg, sizeof(msg), "%s", u.err);
    }
    ret = files_page(req, msg);
    if (!ok && left > DRAIN_MAX) {
        return ESP_FAIL;
    }
    return ret;
}

// --- Password page ---

static esp_err_t pass_page(httpd_req_t *req, const char *msg)
{
    page_start("Web password", NULL, NAV_PASS);
    note(msg);
    card(NULL);
    bool set = web_pass_is_set();
    pf("<p>The pages need it over Wi-Fi, as user %s. Over the PDA's dial-up they don't. %s</p>",
       WEB_USER, set ? "A password is set." : "No password is set, so Wi-Fi can't use them.");
    pf("<form method=\"post\" action=\"/pass\">");
    token_field();
    pf("New password:<br><input type=\"password\" name=\"p\" size=\"16\" maxlength=\"%d\"><br>"
       "Again:<br><input type=\"password\" name=\"q\" size=\"16\" maxlength=\"%d\"><br>"
       "<input type=\"submit\" value=\"Set\"></form>", WEB_PASS_MAX, WEB_PASS_MAX);
    if (set) {
        pf("<form class=\"off\" method=\"post\" action=\"/pass\">");
        token_field();
        pf("<input type=\"hidden\" name=\"off\" value=\"1\"><input type=\"submit\" value=\"Turn off\"></form>");
    }
    card_end();
    return page_send(req, NULL);
}

static esp_err_t pass_get_h(httpd_req_t *req)
{
    esp_err_t ret = ESP_OK;
    if (!allowed(req, &ret)) {
        return ret;
    }
    return pass_page(req, NULL);
}

static esp_err_t pass_post_h(httpd_req_t *req)
{
    esp_err_t ret = ESP_OK;
    if (!changing_form(req, &ret)) {
        wipe_body();
        return ret;
    }
    char p[WEB_PASS_MAX + 1], q[WEB_PASS_MAX + 1], off[4];
    const char *msg;
    if (web_form_get(mem->body, "off", off, sizeof(off))) {
        msg = web_pass_set(NULL) ? "Password off. Wi-Fi can't use the pages now." : "Couldn't save it.";
    } else if (!web_form_get(mem->body, "p", p, sizeof(p)) || !web_form_get(mem->body, "q", q, sizeof(q)) ||
               !web_pass_valid(p)) {
        msg = "A password is 4 to 64 characters, letters, digits, spaces or symbols.";
    } else if (!web_same(p, q)) {
        msg = "The two didn't match.";
    } else {
        msg = web_pass_set(p) ? "Password set." : "Couldn't save it.";
    }
    memset(p, 0, sizeof(p));
    memset(q, 0, sizeof(q));
    wipe_body();
    return pass_page(req, msg);
}

bool web_drive_lock(void)
{
    return !drive_mx || xSemaphoreTake(drive_mx, 0) == pdTRUE;
}

void web_drive_unlock(void)
{
    if (drive_mx) {
        xSemaphoreGive(drive_mx);
    }
}

// --- Stylesheet ---

// Served to anyone, so the password and wrong-address pages get it too.
// It holds nothing private.
static esp_err_t css_get(httpd_req_t *req)
{
    httpd_resp_set_type(req, "text/css");
    // A new stylesheet comes with a new URL (webcss.h).
    httpd_resp_set_hdr(req, "Cache-Control", "max-age=31536000");
    return httpd_resp_send(req, web_css, (ssize_t)web_css_len);
}

// The web proxy's own pages, answered by its workers.
static esp_err_t go_h(httpd_req_t *req)
{
    // Only for the PDA on the current call, like the proxy on port 8080.
    if (!from_pda(req)) {
        return message_page(req, "403 Forbidden", "Web proxy",
                            "The web proxy works from the PDA while it's dialled in.", NULL);
    }
    esp_err_t ret;
    if (!allowed(req, &ret)) {
        return ret;
    }
    return webproxy_go(req);
}

// --- Start ---

void web_start(void)
{
    mem = heap_caps_calloc(1, sizeof(web_mem), MALLOC_CAP_SPIRAM);
    if (!mem) {
        ESP_LOGE(TAG, "out of memory, no web pages");
        return;
    }
    drive_mx = xSemaphoreCreateMutex();
    if (!drive_mx) {
        ESP_LOGE(TAG, "out of memory, no web pages");
        return;
    }
    snprintf(token, sizeof(token), "%08lx%08lx", (unsigned long)esp_random(), (unsigned long)esp_random());

    httpd_config_t cfg = HTTPD_DEFAULT_CONFIG();
    cfg.stack_size = 6144;
    cfg.task_priority = 3;
    cfg.core_id = 0;               // away from the irda task on core 1
    // Up to 4 can be held by /go jobs (GO_MAX in webproxy.c). LRU purge
    // skips sockets under an async request, so it only closes the others.
    cfg.max_open_sockets = 6;
    cfg.max_uri_handlers = 32;
    cfg.lru_purge_enable = true;
    cfg.recv_wait_timeout = 10;    // PPP over IR is slow
    cfg.send_wait_timeout = 10;
    httpd_handle_t server = NULL;
    if (httpd_start(&server, &cfg) != ESP_OK) {
        ESP_LOGE(TAG, "server didn't start");
        return;
    }
    static const struct {
        const char *uri;
        httpd_method_t method;
        esp_err_t (*fn)(httpd_req_t *);
    } routes[] = {
        {"/", HTTP_GET, status_get},
        {"/tls", HTTP_POST, tls_post_h},
        {"/tls/plain", HTTP_POST, plain_post_h},
        {"/proxy", HTTP_POST, proxy_post_h},
        {"/proxy/set", HTTP_POST, proxy_set_h},
        {"/irhost", HTTP_POST, irhost_post_h},
        {"/irhost/key", HTTP_POST, irhost_key_h},
        {"/pair/del", HTTP_POST, pair_del_h},
        {"/pair/ren", HTTP_POST, pair_ren_h},
        {"/wifi", HTTP_GET, wifi_get_h},
        {"/wifi/scan", HTTP_POST, wifi_scan_h},
        {"/wifi/join", HTTP_POST, wifi_join_h},
        {"/wifi/forget", HTTP_POST, wifi_forget_h},
        {"/tz", HTTP_GET, tz_get_h},
        {"/tz", HTTP_POST, tz_post_h},
        {"/phone", HTTP_GET, phone_get_h},
        {"/phone/add", HTTP_POST, phone_add_h},
        {"/phone/del", HTTP_POST, phone_del_h},
        {"/phone/strict", HTTP_POST, phone_strict_h},
        {"/files", HTTP_GET, files_get_h},
        {"/get", HTTP_GET, get_h},
        {"/del", HTTP_GET, del_get_h},
        {"/del", HTTP_POST, del_post_h},
        {"/up", HTTP_POST, up_h},
        {"/cpy", HTTP_GET, cpy_get_h},
        {"/cpy", HTTP_POST, cpy_post_h},
        {"/pass", HTTP_GET, pass_get_h},
        {"/pass", HTTP_POST, pass_post_h},
        {"/go", HTTP_GET, go_h},
        {"/go", HTTP_POST, go_h},
        {WEB_CSS_URL, HTTP_GET, css_get},
    };
    for (size_t i = 0; i < sizeof(routes) / sizeof(routes[0]); i++) {
        httpd_uri_t u = {.uri = routes[i].uri, .method = routes[i].method, .handler = routes[i].fn};
        if (httpd_register_uri_handler(server, &u) != ESP_OK) {
            ESP_LOGE(TAG, "can't add %s", routes[i].uri);
        }
    }

    // mDNS answers on the Wi-Fi station only, once it has an address.
    if (mdns_init() == ESP_OK) {
        mdns_hostname_set("pollen");
        mdns_instance_name_set("Pollen");
        mdns_service_add("Pollen", "_http", "_tcp", 80, NULL, 0);
    } else {
        ESP_LOGE(TAG, "mDNS didn't start");
    }
    ESP_LOGI(TAG, "web pages on port 80");
}
