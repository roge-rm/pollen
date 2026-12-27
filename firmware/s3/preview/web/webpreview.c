// SPDX-License-Identifier: GPL-3.0-or-later
// Web page preview on the PC: builds main/web.c against the stand-ins in
// stub/ and fake state below, calls its page handlers and writes each page
// to OUT/html/NAME.html, plus NAME-nocss.html with the stylesheet left out.
// Files come from a fake /data and /usb made under OUT/fs.
#include <dirent.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>
#include <utime.h>

static char pv_root[700];

// /data/... and /usb/... go to the fake tree.
static const char *pv_path(const char *p)
{
    static char buf[4][1024];
    static int k;
    if (strncmp(p, "/data", 5) && strncmp(p, "/usb", 4)) {
        return p;
    }
    k = (k + 1) & 3;
    snprintf(buf[k], sizeof(buf[k]), "%s%s", pv_root, p);
    return buf[k];
}

static DIR *pv_opendir(const char *p) { return opendir(pv_path(p)); }
static int pv_stat(const char *p, struct stat *st) { return stat(pv_path(p), st); }
static FILE *pv_fopen(const char *p, const char *m) { return fopen(pv_path(p), m); }
static int pv_unlink(const char *p) { return unlink(pv_path(p)); }
static int pv_rename(const char *a, const char *b) { return rename(pv_path(a), pv_path(b)); }
#define opendir(p) pv_opendir(p)
#define stat(p, s) pv_stat(p, s)
#define fopen(p, m) pv_fopen(p, m)
#define unlink(p) pv_unlink(p)
#define rename(a, b) pv_rename(a, b)

#include "web.c"

#undef opendir
#undef stat
#undef fopen
#undef unlink
#undef rename

// --- Fake state ---

static wifi_phase g_wifi = WIFI_UP;
static const char *g_ssid = "Cedar Lane";
static wifi_scan_state g_scan = WIFI_SCAN_IDLE;
static wifi_try_state g_try = WIFI_TRY_NONE;
static bool g_pass = true;
static uistate g_us;
static bool g_call_ppp, g_call_bbs;
static uint32_t g_free_kb = 9140, g_total_kb = 12224;
static bool g_host_has;
static usb_mode g_usb_mode = USB_MODE_DRIVE;
static bool g_strict;

uint32_t esp_random(void) { return 0x1234abcd; }
int64_t esp_timer_get_time(void) { return 0; }

esp_err_t esp_vfs_fat_info(const char *base, uint64_t *total, uint64_t *free_bytes)
{
    (void)base;
    *total = (uint64_t)g_total_kb * 1024;
    *free_bytes = (uint64_t)g_free_kb * 1024;
    return ESP_OK;
}

esp_err_t nvs_open(const char *ns, int mode, nvs_handle_t *h) { (void)ns; (void)mode; *h = 1; return ESP_OK; }
esp_err_t nvs_get_str(nvs_handle_t h, const char *key, char *out, size_t *len)
{
    (void)h; (void)key;
    if (!g_pass) {
        return ESP_ERR_NVS_NOT_FOUND;
    }
    snprintf(out, *len, "secret");
    return ESP_OK;
}
esp_err_t nvs_set_str(nvs_handle_t h, const char *key, const char *v) { (void)h; (void)key; (void)v; return ESP_OK; }
esp_err_t nvs_erase_key(nvs_handle_t h, const char *key) { (void)h; (void)key; return ESP_OK; }
esp_err_t nvs_commit(nvs_handle_t h) { (void)h; return ESP_OK; }
void nvs_close(nvs_handle_t h) { (void)h; }

static char g_reply[PAGE_MAX + 1];
static size_t g_reply_len;
static char g_status[64], g_type[64];

esp_err_t httpd_start(httpd_handle_t *h, const httpd_config_t *cfg) { (void)cfg; *h = (void *)1; return ESP_OK; }
esp_err_t httpd_register_uri_handler(httpd_handle_t h, const httpd_uri_t *u) { (void)h; (void)u; return ESP_OK; }
esp_err_t httpd_resp_set_status(httpd_req_t *r, const char *s) { (void)r; snprintf(g_status, sizeof(g_status), "%s", s); return ESP_OK; }
esp_err_t httpd_resp_set_type(httpd_req_t *r, const char *t) { (void)r; snprintf(g_type, sizeof(g_type), "%s", t); return ESP_OK; }
esp_err_t httpd_resp_set_hdr(httpd_req_t *r, const char *f, const char *v) { (void)r; (void)f; (void)v; return ESP_OK; }
esp_err_t httpd_resp_send(httpd_req_t *r, const char *buf, ssize_t len)
{
    (void)r;
    if (len < 0) {
        len = (ssize_t)strlen(buf);
    }
    memcpy(g_reply, buf, (size_t)len);
    g_reply[len] = 0;
    g_reply_len = (size_t)len;
    return ESP_OK;
}

static const char *hdr(httpd_req_t *r, const char *f)
{
    if (strcasecmp(f, "Host") == 0) {
        return "pollen.local";
    }
    if (strcasecmp(f, "Authorization") == 0) {
        return r->auth;
    }
    return NULL;
}
size_t httpd_req_get_hdr_value_len(httpd_req_t *r, const char *f)
{
    const char *v = hdr(r, f);
    return v ? strlen(v) : 0;
}
esp_err_t httpd_req_get_hdr_value_str(httpd_req_t *r, const char *f, char *val, size_t size)
{
    const char *v = hdr(r, f);
    if (!v || strlen(v) >= size) {
        return ESP_FAIL;
    }
    strcpy(val, v);
    return ESP_OK;
}
esp_err_t httpd_req_get_url_query_str(httpd_req_t *r, char *buf, size_t size)
{
    if (!r->query || strlen(r->query) >= size) {
        return ESP_FAIL;
    }
    strcpy(buf, r->query);
    return ESP_OK;
}
int httpd_req_to_sockfd(httpd_req_t *r) { (void)r; return -1; }
int httpd_req_recv(httpd_req_t *r, char *buf, size_t size) { (void)r; (void)buf; (void)size; return -1; }
int httpd_send(httpd_req_t *r, const char *buf, size_t size) { (void)r; (void)buf; return (int)size; }

wifi_phase wifi_get(char ssid_out[WIFI_SSID_MAX + 1])
{
    snprintf(ssid_out, WIFI_SSID_MAX + 1, "%s", g_wifi == WIFI_OFF ? "" : g_ssid);
    return g_wifi;
}
uint32_t wifi_ip(void) { return g_wifi == WIFI_UP ? htonl(0xc0a8012a) : 0; }   // 192.168.1.42
void wifi_saved_ssid(char out[WIFI_SSID_MAX + 1]) { snprintf(out, WIFI_SSID_MAX + 1, "%s", g_wifi == WIFI_OFF ? "" : g_ssid); }
wifi_scan_state wifi_scan_state_get(void) { return g_scan; }
wifi_try_state wifi_try_get(wifi_fail *why) { *why = WIFI_FAIL_PASSWORD; return g_try; }
int wifi_scan_results(wifi_net *out, int max)
{
    static const wifi_net nets[] = {
        {"Cedar Lane", -48, true}, {"Birch House", -61, true}, {"Coffee Corner Guest", -70, false},
        {"SHAW-5G-A8C1", -77, true}, {"", -80, true}, {"Basement printer", -86, true},
    };
    int n = (int)(sizeof(nets) / sizeof(nets[0]));
    if (n > max) {
        n = max;
    }
    memcpy(out, nets, sizeof(nets[0]) * (size_t)n);
    return n;
}
void wifi_scan_start(void) {}
bool wifi_try(const char *ssid, const char *pass) { (void)ssid; (void)pass; return true; }
void wifi_forget(void) {}
bool tz_set(const char *tz) { (void)tz; return true; }
void tz_copy(char *out, size_t size) { snprintf(out, size, "MST7"); }

void uis_get(uistate *out) { *out = g_us; }
void pppserver_status(pppserver_state *st)
{
    memset(st, 0, sizeof(*st));
    st->line = g_call_ppp;
    st->peer_ip = g_call_ppp ? htonl(0xc0a8fa02) : 0;
}
static bool g_tls;
bool tls_offload_on(void) { return g_tls; }
bool tls_offload_set(bool on) { g_tls = on; return true; }
static bool g_plain;
bool tls_plain_on(void) { return g_plain; }
bool tls_plain_set(bool on) { g_plain = on; return true; }
esp_err_t webproxy_go(httpd_req_t *req) { (void)req; return ESP_OK; }
static bool g_proxy = true;
bool webproxy_on(void) { return g_proxy; }
bool webproxy_set(bool on) { g_proxy = on; return true; }
int webproxy_page_kb(void) { return 30; }
bool webproxy_set_page_kb(int kb) { (void)kb; return true; }
webproxy_pictures_mode webproxy_pictures(void) { return WEBPROXY_PICTURES_GREY; }
bool webproxy_set_pictures(webproxy_pictures_mode m) { (void)m; return true; }
int webproxy_picture_width(void) { return 160; }
bool webproxy_set_picture_width(int width) { (void)width; return true; }
bool webproxy_wiki(void) { return true; }
bool webproxy_set_wiki(bool on) { (void)on; return true; }
hostlink_owner_t hostlink_owner(void) { return (hostlink_owner_t){0, 0, 0}; }
const char *irh_mode_name(uint8_t mode) { (void)mode; return "sync"; }
static bool g_irtcp = true;
bool irtcp_set(bool on) { g_irtcp = on; return true; }
bool irtcp_key_new(void) { return true; }
void irtcp_status(irtcp_state *st)
{
    memset(st, 0, sizeof(*st));
    st->on = st->ready = st->listening = g_irtcp;
}
bool irtcp_key(char out[IRK_KEY_LEN + 1]) { snprintf(out, IRK_KEY_LEN + 1, "K7QW3RMX"); return true; }
bool irtcp_fingerprint(char out[IRK_FP_TEXT])
{
    snprintf(out, IRK_FP_TEXT, "0A:1B:2C:3D:4E:5F:70:81:92:A3:B4:C5:D6:E7:F8:09:"
             "1A:2B:3C:4D:5E:6F:80:91:A2:B3:C4:D5:E6:F7:08:19");
    return true;
}
static const char g_devs[][PAIR_ID_MAX + 1] = {"dana-1", "office-dana"};
int pair_names(char names[PAIR_MAX][PAIR_ID_MAX + 1])
{
    int n = (int)(sizeof(g_devs) / sizeof(g_devs[0]));
    memcpy(names, g_devs, sizeof(g_devs));
    return n;
}
pair_result pair_forget(const char *id) { (void)id; return PAIR_OK; }
pair_result pair_rename(const char *from, const char *to) { (void)from; return pairlist_name_ok(to) ? PAIR_OK : PAIR_BADNAME; }
void bbs_status(bbs_state *st)
{
    memset(st, 0, sizeof(*st));
    st->connected = g_call_bbs;
    snprintf(st->name, sizeof(st->name), "Level 29");
}

void storage_status(storage_state *st)
{
    memset(st, 0, sizeof(*st));
    st->host = true;
    st->host_has = g_host_has;
    st->owned = !g_host_has;
    st->available = true;
}
uint32_t storage_free_kb(void) { return g_free_kb; }
uint32_t storage_total_kb(void) { return g_total_kb; }
bool storage_acquire_wait(uint32_t ms) { (void)ms; return !g_host_has; }
bool storage_available(void) { return true; }
void storage_release(void) {}
void storage_refresh_free(void) {}

usb_mode usbhost_mode(void) { return g_usb_mode; }
usbhost_state usbhost_get_state(void) { return USBHOST_MOUNTED; }
bool usbhost_acquire(void) { return true; }
void usbhost_release(void) {}
uint32_t usbhost_free_kb(void) { return 11800000; }
uint32_t usbhost_total_kb(void) { return 15200000; }
bool usbhost_copy(const char *src, const char *dir, char *made, size_t made_size)
{
    (void)src; (void)dir; (void)made; (void)made_size;
    return true;
}

void phonefile_cached(phonebook *pb)
{
    memset(pb, 0, sizeof(*pb));
    static const char *lines[] = {
        "5551000 bbs.level29.org:23 Level 29",
        "5551001 particlesbbs.dyndns.org:6400 Particles!",
        "5551002 telehack.com:23 Telehack",
        "5551003 192.168.1.20:2323 raw Home server",
    };
    for (size_t i = 0; i < sizeof(lines) / sizeof(lines[0]); i++) {
        phonebook_parse_line(lines[i], strlen(lines[i]), &pb->e[pb->count++]);
    }
    pb->strict = g_strict;
}
phonefile_result phonefile_change(const char *del, const char *add, int strict, int *removed)
{
    (void)del; (void)add; (void)strict;
    *removed = 0;
    return PHONEFILE_OK;
}
const char *phonefile_error(phonefile_result r) { (void)r; return "error"; }

// --- The fake drive ---

static void mkfile(const char *dir, const char *name, long size, int days_ago)
{
    char p[1024];
    snprintf(p, sizeof(p), "%s%s/%s", pv_root, dir, name);
    FILE *f = fopen(p, "wb");
    if (!f) {
        perror(p);
        exit(1);
    }
    fclose(f);
    if (truncate(p, size) != 0) {
        perror(p);
    }
    struct utimbuf t;
    t.actime = t.modtime = 1797000000 - days_ago * 86400 - (days_ago * 3517) % 86400;
    utime(p, &t);
}

static void mkdirs(const char *root)
{
    snprintf(pv_root, sizeof(pv_root), "%s", root);
    const char *dirs[] = {"", "/data", "/data/inbox", "/data/outbox", "/usb", "/usb/Games", "/usb/Pollen",
                          "/usb/Pollen/inbox", "/usb/Ebooks"};
    for (size_t i = 0; i < sizeof(dirs) / sizeof(dirs[0]); i++) {
        char p[1024];
        snprintf(p, sizeof(p), "%s%s", root, dirs[i]);
        mkdir(p, 0755);
    }
}

static void fs_normal(const char *root)
{
    mkdirs(root);
    mkfile("/data/inbox", "Memo 2026-12-10.txt", 412, 1);
    mkfile("/data/inbox", "Kevin Tran.vcf", 288, 2);
    mkfile("/data/inbox", "Photo_0042.jpg", 48211, 3);
    mkfile("/data/inbox", "Grocery list.txt", 97, 9);
    mkfile("/data/outbox", "AcidSolitaire.prc", 487745, 2);
    mkfile("/data/outbox", "Vexed.prc", 61440, 6);
    mkfile("/data/outbox", "PalmReader Alice in Wonderland.pdb", 158212, 14);
    mkfile("/usb", "notes.txt", 2048, 30);
    mkfile("/usb/Games", "Solitaire.prc", 97321, 40);
    mkfile("/usb/Games", "Bejeweled.prc", 290112, 41);
    mkfile("/usb/Games", "SimCity.prc", 812700, 43);
    mkfile("/usb/Games", "Tetris.prc", 33410, 44);
}

static void fs_many(const char *root)
{
    mkdirs(root);
    for (int i = 0; i < 300; i++) {
        char name[64];
        snprintf(name, sizeof(name), "Beamed memo number %03d.txt", i);
        mkfile("/data/inbox", name, 1000 + i * 37, i % 30);
    }
}

// --- Pages ---

static char out_dir[512];
static FILE *sizes;

static void save(const char *name)
{
    char p[1024];
    snprintf(p, sizeof(p), "%s/html/%s.html", out_dir, name);
    FILE *f = fopen(p, "w");
    if (!f) {
        perror(p);
        exit(1);
    }
    // The stylesheet's absolute URL as a relative one, so it loads from a file.
    const char *s = g_reply;
#ifdef WEB_CSS_URL
    const char *css = strstr(s, "href=\"" WEB_CSS_URL "\"");
    if (css) {
        fwrite(s, 1, (size_t)(css - s), f);
        fprintf(f, "href=\"%s\"", WEB_CSS_URL + 1);
        s = css + strlen("href=\"" WEB_CSS_URL "\"");
    }
#endif
    fputs(s, f);
    fclose(f);
    int rows = 0;
    for (const char *t = g_reply; (t = strstr(t, "<tr")); t++) {
        rows++;
    }
    fprintf(sizes, "%-14s %6zu bytes  %3d rows%s  %s\n", name, g_reply_len, rows,
            strstr(g_reply, "(cut short)") ? "  cut short" : "", g_status[0] ? g_status : "200 OK");

#ifdef WEB_CSS_URL
    // Without the stylesheet.
    snprintf(p, sizeof(p), "%s/html/%s-nocss.html", out_dir, name);
    f = fopen(p, "w");
    css = strstr(g_reply, "<link");
    const char *end = css ? strchr(css, '>') : NULL;
    if (css && end) {
        fwrite(g_reply, 1, (size_t)(css - g_reply), f);
        fputs(end + 1, f);
    } else {
        fputs(g_reply, f);
    }
    fclose(f);
#endif
}

static httpd_req_t rq(const char *uri, const char *query)
{
    g_status[0] = 0;
    httpd_req_t r = {.uri = uri, .query = query, .auth = "Basic cG9sbGVuOnNlY3JldA=="};
    return r;
}

int main(int argc, char **argv)
{
    if (argc < 2) {
        fprintf(stderr, "usage: webpreview OUT\n");
        return 1;
    }
    snprintf(out_dir, sizeof(out_dir), "%s", argv[1]);
    char p[1024];
    snprintf(p, sizeof(p), "%s/html", out_dir);
    mkdir(out_dir, 0755);
    mkdir(p, 0755);
    snprintf(p, sizeof(p), "%s/sizes.txt", out_dir);
    sizes = fopen(p, "w");
    setenv("TZ", "MST7", 1);
    tzset();

    char fs1[600], fs2[600];
    snprintf(fs1, sizeof(fs1), "%s/fs", out_dir);
    snprintf(fs2, sizeof(fs2), "%s/fs-many", out_dir);
    mkdir(fs1, 0755);
    mkdir(fs2, 0755);
    fs_many(fs2);
    fs_normal(fs1);

    web_start();
    httpd_req_t r;

#ifdef WEB_CSS_URL
    r = rq(WEB_CSS_URL, NULL);
    css_get(&r);
    snprintf(p, sizeof(p), "%s/html/%s", out_dir, WEB_CSS_URL + 1);
    FILE *f = fopen(p, "w");
    fwrite(g_reply, 1, g_reply_len, f);
    fclose(f);
    fprintf(sizes, "%-14s %6zu bytes\n", "stylesheet", g_reply_len);
#endif

    // Status: a PDA linked and beaming, dialled in.
    g_us.linked = true;
    snprintf(g_us.peer, sizeof(g_us.peer), "TX");
    g_us.baud = 115200;
    g_us.beaming = true;
    snprintf(g_us.beam_name, sizeof(g_us.beam_name), "AcidSolitaire.prc");
    g_us.beam_done = 201 * 1024;
    g_us.beam_total = 476 * 1024;
    g_us.call_active = true;
    g_call_ppp = true;
    snprintf(g_us.last, sizeof(g_us.last), "Got Memo 2026-12-10.txt");
    r = rq("/", NULL);
    status_get(&r);
    save("status");

    // Status: idle.
    memset(&g_us, 0, sizeof(g_us));
    g_call_ppp = false;
    g_wifi = WIFI_JOINING;
    r = rq("/", NULL);
    status_get(&r);
    save("status-idle");
    g_wifi = WIFI_UP;

    g_scan = WIFI_SCAN_DONE;
    r = rq("/wifi", NULL);
    wifi_get_h(&r);
    save("wifi");
    g_scan = WIFI_SCAN_IDLE;
    g_try = WIFI_TRY_FAILED;
    snprintf(try_ssid, sizeof(try_ssid), "Birch House");
    r = rq("/wifi", NULL);
    wifi_page(&r, NULL);
    save("wifi-failed");
    g_try = WIFI_TRY_NONE;
    try_ssid[0] = 0;

    r = rq("/tz", NULL);
    tz_page(&r, "Time zone set.");
    save("tz");

    r = rq("/phone", NULL);
    phone_page(&r, "Added.");
    save("phone");

    r = rq("/files", NULL);
    files_get_h(&r);
    save("files");
    r = rq("/files", "u=Games");
    files_page_in(&r, "Copied to the outbox.", "Games");
    save("files-drive");

    snprintf(pv_root, sizeof(pv_root), "%s", fs2);
    g_usb_mode = USB_MODE_COMPUTER;
    r = rq("/files", NULL);
    files_get_h(&r);
    save("files-many");
    snprintf(pv_root, sizeof(pv_root), "%s", fs1);
    g_usb_mode = USB_MODE_DRIVE;

    r = rq("/del", "d=out&n=Vexed.prc");
    del_get_h(&r);
    save("delete");
    r = rq("/cpy", "n=Games%2FSimCity.prc");
    cpy_get_h(&r);
    save("copy");

    r = rq("/pass", NULL);
    pass_get_h(&r);
    save("pass");

    g_host_has = true;
    r = rq("/files", NULL);
    files_get_h(&r);
    save("busy");
    g_host_has = false;

    r = rq("/", NULL);
    r.auth = NULL;
    status_get(&r);
    save("login");

    g_pass = false;
    r = rq("/", NULL);
    status_get(&r);
    save("nopass");
    g_pass = true;

    fclose(sizes);
    return 0;
}
