// SPDX-License-Identifier: GPL-3.0-or-later
// The web proxy on the PC: runs a saved page through the HTML filter,
// charset conversion and page split as Pollen would, and writes the parts
// to a folder to look at; or turns a picture into the GIF the PDA gets.
//
// proxytool PAGE.html URL OUTDIR [go|proxy] [charset] [page KB] [picture width, 0 for off]
// proxytool pic PICTURE OUT.gif [grey|colour] [width]
// proxytool wikifeed LANG [OUTDIR] [REPLY.json] [go|proxy]
// proxytool wiki LANG TITLE [SECTION|all|langs|fullN] [OUTDIR] [REPLY.json] [go|proxy] [pics]
// proxytool wikidoc LANG TITLE [OUTDIR] [REPLY.json]
//
// The API is asked for gzip, as Pollen asks, and the reply saved as it
// came; gzipped replies are inflated with gunzip.c as they are read.
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include "gunzip.h"
#include "htmlfilter.h"
#include "pagesplit.h"
#include "httpx.h"
#include "picture.h"
#include "wikiart.h"
#include "wikidoc.h"
#include "wikipage.h"

#define WIKI_OUT "/srv/downloads/temp/debug/pollen/proxy"

#define OUT_MAX (512 * 1024)

typedef struct {
    char *buf;
    size_t len;
    bool full;
} sink;

static void out(void *user, const char *data, size_t n)
{
    sink *s = user;
    if (s->len + n > OUT_MAX) {
        s->full = true;
        return;
    }
    memcpy(s->buf + s->len, data, n);
    s->len += n;
}

static bool write_file(const char *dir, const char *name, const char *data, size_t n)
{
    char path[1024];
    snprintf(path, sizeof(path), "%s/%s", dir, name);
    FILE *fp = fopen(path, "wb");
    if (!fp) {
        fprintf(stderr, "%s: %s\n", path, strerror(errno));
        return false;
    }
    bool ok = fwrite(data, 1, n, fp) == n;
    return fclose(fp) == 0 && ok;
}

static int file_read(void *user, uint8_t *buf, size_t n)
{
    // In the sizes a TLS read gives.
    if (n > 4096) {
        n = 4096;
    }
    size_t k = fread(buf, 1, n, user);
    return ferror((FILE *)user) ? -1 : (int)k;
}

static int picture(int argc, char **argv)
{
    if (argc < 4) {
        fprintf(stderr, "usage: %s pic PICTURE OUT.gif [grey|colour] [width]\n", argv[0]);
        return 2;
    }
    pic_options opt = {
        .colours = argc > 4 && !strcmp(argv[4], "colour") ? PIC_COLOUR : PIC_GREY,
        .width = argc > 5 ? atoi(argv[5]) : 160,
    };
    FILE *fp = fopen(argv[2], "rb");
    if (!fp) {
        fprintf(stderr, "%s: %s\n", argv[2], strerror(errno));
        return 1;
    }
    pic_out o;
    pic_result r = pic_convert(file_read, fp, &opt, &o);
    long src = ftell(fp);
    fclose(fp);
    printf("%s: %s %dx%d, %ld bytes", argv[2], o.kind, o.src_w, o.src_h, src);
    if (r != PIC_OK) {
        printf(": %s, the PDA gets a blank GIF\n", pic_result_text(r));
        return 1;
    }
    printf(" -> %dx%d %s GIF, %zu bytes\n", o.w, o.h, opt.colours == PIC_COLOUR ? "colour" : "grey", o.len);
    FILE *out = fopen(argv[3], "wb");
    bool ok = out && fwrite(o.gif, 1, o.len, out) == o.len;
    if (out && fclose(out)) {
        ok = false;
    }
    pic_free(&o);
    if (!ok) {
        fprintf(stderr, "%s: couldn't write it\n", argv[3]);
    }
    return ok ? 0 : 1;
}

// Fetches url with curl as Pollen asks the API (gzip), into file as it came.
static bool curl_json(const char *url, const char *file)
{
    printf("%s\n", url);
    fflush(stdout);
    pid_t pid = fork();
    if (pid == 0) {
        execlp("curl", "curl", "-s", "-g", "-A", HTTPX_USER_AGENT, "-H", "Accept: application/json", "-H",
               "Accept-Encoding: gzip", "-o", file, "-w", "HTTP %{http_code}, %{size_download} bytes\n", url,
               (char *)NULL);
        _exit(127);
    }
    int st = 0;
    if (pid < 0 || waitpid(pid, &st, 0) < 0 || !WIFEXITED(st) || WEXITSTATUS(st)) {
        fprintf(stderr, "curl failed\n");
        return false;
    }
    // Wikimedia's rate limit: a few seconds before the next request.
    sleep(3);
    return true;
}

static void inflated(void *user, const uint8_t *data, size_t n)
{
    jx_feed(user, data, n);
}

static size_t last_json;    // the JSON bytes in the last reply fed, inflated

// A reply file fed to a reader, inflated if it is gzip; returns its size.
static size_t feed_file(const char *file, jx *j, bool *ok)
{
    FILE *fp = fopen(file, "rb");
    if (!fp) {
        fprintf(stderr, "%s: %s\n", file, strerror(errno));
        *ok = false;
        return 0;
    }
    static gz z;
    bool zipped = false, first = true, zok = true;
    // In the sizes a TLS read gives.
    uint8_t chunk[4096];
    size_t raw = 0, n;
    while ((n = fread(chunk, 1, sizeof(chunk), fp)) > 0) {
        if (first) {
            zipped = n >= 2 && chunk[0] == 0x1f && chunk[1] == 0x8b;
            if (zipped) {
                gz_init(&z, inflated, j);
            }
            first = false;
        }
        raw += n;
        if (zipped) {
            zok = zok && gz_feed(&z, chunk, n);
        } else {
            jx_feed(j, chunk, n);
        }
    }
    fclose(fp);
    last_json = zipped ? z.size : raw;
    if (zipped) {
        printf("  gzip: %zu bytes, %u inflated (%.0f%%)%s%s\n", raw, (unsigned)z.size,
               z.size ? 100.0 * (double)raw / (double)z.size : 0.0, gz_done(&z) ? "" : ", not whole: ",
               gz_done(&z) ? "" : (z.error ? z.error : "cut short"));
        zok = zok && gz_done(&z);
    }
    *ok = jx_finish(j) && zok;
    return raw;
}

// Today's feed for a language, fetched with curl as Pollen asks for it
// (or read from REPLY.json), made into the page the PDA gets.
static int wikifeed(int argc, char **argv)
{
    if (argc < 3 || !wp_lang_valid(argv[2], strlen(argv[2]))) {
        fprintf(stderr, "usage: %s wikifeed LANG [OUTDIR] [REPLY.json] [go|proxy]\n", argv[0]);
        return 2;
    }
    const char *lang = argv[2];
    const char *dir = argc > 3 ? argv[3] : WIKI_OUT;
    urlx_mode mode = argc > 5 && !strcmp(argv[5], "proxy") ? URLX_PROXY : URLX_GO;
    mkdir(dir, 0755);
    time_t now = time(NULL);
    struct tm tm;
    localtime_r(&now, &tm);
    static const char *const months[] = {"January", "February", "March",     "April",   "May",      "June",
                                         "July",    "August",   "September", "October", "November", "December"};
    char reply[1024];
    if (argc > 4) {
        snprintf(reply, sizeof(reply), "%s", argv[4]);
    } else {
        char url[256];
        snprintf(url, sizeof(url), "https://%s.wikipedia.org/api/rest_v1/feed/featured/%04d/%02d/%02d", lang,
                 tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday);
        snprintf(reply, sizeof(reply), "%s/wikifeed-%s.json", dir, lang);
        if (!curl_json(url, reply)) {
            return 1;
        }
    }
    static wp_feed f;
    wp_feed_init(&f);
    bool ok;
    size_t raw = feed_file(reply, &f.j, &ok);
    static char body[64 * 1024], whole[70 * 1024];
    wp_buf b;
    wp_buf_init(&b, body, sizeof(body));
    wp_ctx c = {.mode = mode, .lang = lang};
    if (wp_feed_empty(&f)) {
        wp_portal_page(&c, "Wikipedia has no feed for this language today.", &b);
    } else {
        char date[40];
        snprintf(date, sizeof(date), "%d %s %d", tm.tm_mday, months[tm.tm_mon], tm.tm_year + 1900);
        wp_feed_page(&f, &c, date, &b);
    }
    size_t wl = wp_wrap(whole, sizeof(whole), b.title, body, b.len);
    char name[64];
    snprintf(name, sizeof(name), "wikifeed-%s.html", lang);
    if (!write_file(dir, name, whole, wl)) {
        return 1;
    }
    printf("reply %zu bytes%s, page %zu bytes (%.1f%%)%s: %s/%s\n", raw, ok ? "" : " (bad JSON)", wl,
           raw ? 100.0 * (double)wl / (double)raw : 0.0, wp_feed_empty(&f) ? ", no feed" : "", dir, name);
    printf("featured %s, trending %d, news %d, on this day %d\n", f.tfa.title[0] ? "yes" : "no", f.nread, f.nnews,
           f.nday);
    return 0;
}

static void *grow(void *p, size_t n)
{
    return realloc(p, n);
}

// Wraps a page body as Pollen sends it, writes it and says how big it is.
static size_t wiki_write(const char *dir, const char *name, const wp_buf *b)
{
    size_t size = b->len + 1024;
    char *whole = malloc(size);
    size_t wl = wp_wrap(whole, size, b->title, b->buf, b->len);
    write_file(dir, name, whole, wl);
    static ps_iter it;
    static ps_part part;
    int parts = 0;
    ps_init(&it, b->buf, b->len, 30 * 1024 - 1024);
    while (ps_next(&it, &part)) {
        parts++;
    }
    printf("  %s: %zu bytes, %d part%s of 30 KB%s\n", name, wl, parts, parts == 1 ? "" : "s",
           b->full ? " (cut short)" : "");
    free(whole);
    return wl;
}

// An article as Pollen makes it from the API: the first page, one section,
// every section, or the languages list.
static int wiki(int argc, char **argv)
{
    if (argc < 4 || !wp_lang_valid(argv[2], strlen(argv[2]))) {
        fprintf(stderr, "usage: %s wiki LANG TITLE [SECTION|all|langs|fullN] [OUTDIR] [REPLY.json] [go|proxy] [pics]\n",
                argv[0]);
        return 2;
    }
    const char *lang = argv[2], *title = argv[3];
    const char *which = argc > 4 ? argv[4] : "0";
    const char *dir = argc > 5 && *argv[5] ? argv[5] : WIKI_OUT;
    const char *given = argc > 6 && *argv[6] ? argv[6] : NULL;
    urlx_mode mode = argc > 7 && !strcmp(argv[7], "proxy") ? URLX_PROXY : URLX_GO;
    bool pics = argc > 8 && !strcmp(argv[8], "pics");
    mkdir(dir, 0755);
    char safe[128];
    size_t k = 0;
    for (const char *p = title; *p && k + 1 < sizeof(safe); p++) {
        safe[k++] = (*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') || (*p >= '0' && *p <= '9') ? *p : '_';
    }
    safe[k] = 0;
    char q[WP_TITLE_MAX * 3], url[URLX_MAX], reply[1024];
    if (!urlx_qenc(title, strlen(title), q, sizeof(q))) {
        return 2;
    }
    if (given) {
        snprintf(reply, sizeof(reply), "%s", given);
    } else {
        snprintf(url, sizeof(url),
                 "https://%s.wikipedia.org/w/api.php?action=parse&page=%s&prop=sections|wikitext&redirects=1"
                 "&formatversion=2&format=json",
                 lang, q);
        snprintf(reply, sizeof(reply), "%s/wiki-%s-%s.json", dir, lang, safe);
        if (!curl_json(url, reply)) {
            return 1;
        }
    }
    static wa_article a;
    wa_article_init(&a, grow, 768 * 1024);
    bool ok;
    size_t raw = feed_file(reply, &a.j, &ok);
    wa_locate(&a);
    printf("reply %zu bytes%s: %s, %zu bytes of wikitext%s, %d sections%s%s\n", raw, ok ? "" : " (bad JSON)",
           a.title, a.len, a.cut ? " (cut)" : "", a.nsec, a.from[0] ? ", redirected from " : "", a.from);
    for (int i = 0; i < a.nsec; i++) {
        if (a.sec[i].off == WA_NOOFF) {
            printf("  section %d (%s) not found in the text\n", i + 1, a.sec[i].line);
        }
    }
    wp_ctx c = {.mode = mode, .lang = lang};
    size_t bsize = 2 * a.len + 64 * 1024;
    char *body = malloc(bsize);
    wp_buf b;
    wp_buf_init(&b, body, bsize);
    char name[256];
    if (a.error[0] || !a.title[0]) {
        wa_error_page(title, a.error[0] ? a.error : "nothing", a.info, &c, &b);
        snprintf(name, sizeof(name), "wiki-%s-%s.html", lang, safe);
        wiki_write(dir, name, &b);
        free(body);
        return 0;
    }
    wa_mem m = {.wsize = wt_work_size(a.len), .ibsize = 16384};
    m.work = malloc(m.wsize);
    m.ib = malloc(m.ibsize);
    wa_mark_empty(&a, &c, &m);
    for (int i = 0; i < a.nsec; i++) {
        if (a.sec[i].empty) {
            printf("  section %d (%s) has no text%s\n", i + 1, a.sec[i].line,
                   a.sec[i].hidden ? ", left out" : ", in the contents without a link");
        }
    }
    if (!strncmp(which, "full", 4)) {
        int s = atoi(which + 4);
        if (s < 0 || s > a.nsec) {
            fprintf(stderr, "no section %d\n", s);
            return 1;
        }
        char qt[WP_TITLE_MAX * 3], ffile[1024];
        urlx_qenc(a.title, strlen(a.title), qt, sizeof(qt));
        snprintf(url, sizeof(url),
                 "https://%s.wikipedia.org/w/api.php?action=parse&page=%s&section=%u&prop=text&disableeditsection=1"
                 "&disablelimitreport=1&formatversion=2&format=json",
                 lang, qt, s ? (unsigned)a.sec[s - 1].index : 0u);
        snprintf(ffile, sizeof(ffile), "%s/wiki-%s-%s-full%d.json", dir, lang, safe, s);
        if (!curl_json(url, ffile)) {
            return 1;
        }
        free(body);
        bsize = 256 * 1024;
        body = malloc(bsize);
        wp_buf_init(&b, body, bsize);
        static wa_full x;
        static hf f;
        wa_full_start(&x, &f, &a, s, &c, pics, 160, &b);
        size_t fraw = feed_file(ffile, &x.j, &ok);
        wa_full_end(&x, &a, s, &c);
        printf("full reply %zu bytes%s, %zu JSON%s%s%s\n", fraw, ok || x.cut ? "" : " (bad JSON)", last_json,
               x.cut ? ", cut" : "", x.error[0] ? ", error " : "", x.error);
        snprintf(name, sizeof(name), "wiki-%s-%s-full%d.html", lang, safe, s);
        wiki_write(dir, name, &b);
        free(a.text);
        free(a.sec);
        free(m.work);
        free(m.ib);
        free(body);
        return 0;
    }
    static wa_query qr;
    wa_query_init(&qr, grow);
    if (pics || !strcmp(which, "langs")) {
        char qt[WP_TITLE_MAX * 3], qfile[1024];
        urlx_qenc(a.title, strlen(a.title), qt, sizeof(qt));
        snprintf(url, sizeof(url),
                 "https://%s.wikipedia.org/w/api.php?action=query&prop=pageimages|langlinks&piprop=thumbnail"
                 "&pithumbsize=160&lllimit=max&llprop=langname&llinlanguagecode=%s&redirects=1&formatversion=2"
                 "&format=json&titles=%s",
                 lang, lang, qt);
        snprintf(qfile, sizeof(qfile), "%s/wiki-%s-%s-query.json", dir, lang, safe);
        if (curl_json(url, qfile)) {
            size_t qraw = feed_file(qfile, &qr.j, &ok);
            printf("query reply %zu bytes%s: picture %s, %d languages\n", qraw, ok ? "" : " (bad JSON)",
                   qr.thumb[0] ? qr.thumb : "none", qr.nlangs);
        }
    }
    size_t total = 0;
    bool all = !strcmp(which, "all");
    if (!strcmp(which, "langs")) {
        wa_langs_page(a.title, qr.langs ? qr.langs : "", qr.langs_len, &c, &b);
        snprintf(name, sizeof(name), "wiki-%s-%s-langs.html", lang, safe);
        total += wiki_write(dir, name, &b);
    } else {
        int from = all ? 0 : atoi(which), to = all ? a.nsec : from;
        for (int s = from; s <= to; s++) {
            wp_buf_init(&b, body, bsize);
            const char *t;
            size_t n;
            if (s == 0) {
                wa_first_page(&a, &c, qr.thumb[0] ? qr.thumb : NULL, !pics, &m, &b);
                snprintf(name, sizeof(name), "wiki-%s-%s.html", lang, safe);
            } else if (s <= a.nsec && wa_section_text(&a, s, &t, &n)) {
                wa_section_page(&a, s, t, n, &c, !pics, &m, &b);
                snprintf(name, sizeof(name), "wiki-%s-%s-%d.html", lang, safe, s);
            } else {
                fprintf(stderr, "no section %d\n", s);
                continue;
            }
            total += wiki_write(dir, name, &b);
        }
    }
    printf("reply %zu bytes, pages %zu bytes in all\n", raw, total);
    free(a.text);
    free(a.sec);
    free(qr.langs);
    free(m.work);
    free(m.ib);
    free(body);
    return 0;
}

// A section past the kept wikitext, fetched alone as Pollen does.
typedef struct {
    const char *lang, *dir, *safe;
    wa_article x;
    bool have;
} doc_fetch;

static bool doc_fetch_cb(void *user, const wa_article *a, int k, const char **s, size_t *n)
{
    doc_fetch *f = user;
    if (f->have) {
        free(f->x.text);
        free(f->x.sec);
        f->have = false;
    }
    char q[WP_TITLE_MAX * 3], url[URLX_MAX], file[1024];
    if (!urlx_qenc(a->title, strlen(a->title), q, sizeof(q))) {
        return false;
    }
    snprintf(url, sizeof(url),
             "https://%s.wikipedia.org/w/api.php?action=parse&page=%s&prop=wikitext&section=%u"
             "&formatversion=2&format=json",
             f->lang, q, (unsigned)a->sec[k - 1].index);
    snprintf(file, sizeof(file), "%s/wiki-%s-%s-sec%d.json", f->dir, f->lang, f->safe, k);
    if (!curl_json(url, file)) {
        return false;
    }
    wa_article_init(&f->x, grow, 768 * 1024);
    f->have = true;
    bool ok;
    feed_file(file, &f->x.j, &ok);
    if (!ok || f->x.error[0]) {
        return false;
    }
    *s = f->x.text ? f->x.text : "";
    *n = wa_own_part(*s, f->x.len);
    return true;
}

// The whole article as Save makes it: a Palm Doc and a CRLF text file.
static int wikidoc(int argc, char **argv)
{
    if (argc < 4 || !wp_lang_valid(argv[2], strlen(argv[2]))) {
        fprintf(stderr, "usage: %s wikidoc LANG TITLE [OUTDIR] [REPLY.json]\n", argv[0]);
        return 2;
    }
    const char *lang = argv[2], *title = argv[3];
    const char *dir = argc > 4 && *argv[4] ? argv[4] : WIKI_OUT;
    const char *given = argc > 5 && *argv[5] ? argv[5] : NULL;
    mkdir(dir, 0755);
    char safe[128];
    size_t k = 0;
    for (const char *p = title; *p && k + 1 < sizeof(safe); p++) {
        safe[k++] = (*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') || (*p >= '0' && *p <= '9') ? *p : '_';
    }
    safe[k] = 0;
    char q[WP_TITLE_MAX * 3], url[URLX_MAX], reply[1024];
    if (!urlx_qenc(title, strlen(title), q, sizeof(q))) {
        return 2;
    }
    if (given) {
        snprintf(reply, sizeof(reply), "%s", given);
    } else {
        snprintf(url, sizeof(url),
                 "https://%s.wikipedia.org/w/api.php?action=parse&page=%s&prop=sections|wikitext&redirects=1"
                 "&formatversion=2&format=json",
                 lang, q);
        snprintf(reply, sizeof(reply), "%s/wiki-%s-%s.json", dir, lang, safe);
        if (!curl_json(url, reply)) {
            return 1;
        }
    }
    static wa_article a;
    wa_article_init(&a, grow, 768 * 1024);
    bool ok;
    size_t raw = feed_file(reply, &a.j, &ok);
    wa_locate(&a);
    if (!ok || a.error[0] || !a.title[0]) {
        fprintf(stderr, "no article: %s %s\n", a.error, a.info);
        return 1;
    }
    printf("reply %zu bytes: %s, %zu bytes of wikitext%s, %d sections\n", raw, a.title, a.len, a.cut ? " (cut)" : "",
           a.nsec);
    wp_ctx c = {.mode = URLX_GO, .lang = lang};
    static wd_mem m;
    m.m.wsize = wt_work_size(a.len > 96 * 1024 ? a.len : 96 * 1024);
    m.m.ibsize = 16384;
    m.hsize = 2 * (a.len > 96 * 1024 ? a.len : 96 * 1024) + 32768;
    m.m.work = malloc(m.m.wsize);
    m.m.ib = malloc(m.m.ibsize);
    m.html = malloc(m.hsize);
    wa_mem em = m.m;
    em.wsize = wt_work_size(WA_EMPTY_MAX);
    wa_mark_empty(&a, &c, &em);
    static char text[WD_TEXT_MAX + WD_SLACK];
    static pd_mark marks[WD_MARKS_MAX];
    static wd_doc d;
    wd_init(&d, text, sizeof(text), marks, WD_MARKS_MAX);
    static doc_fetch f;
    f.lang = lang;
    f.dir = dir;
    f.safe = safe;
    bool whole = wd_article(&d, &a, &c, &m, doc_fetch_cb, &f);
    char name[WD_FILE_BASE + 8];
    wd_file_name(a.title, ".pdb", name, sizeof(name));
    size_t size = pd_max_size(d.len, d.nmarks);
    uint8_t *pdb = malloc(size);
    static pd_work pw;
    char db[PD_NAME_MAX + 1];
    wd_db_name(a.title, db);
    time_t now = time(NULL);
    struct tm tm;
    localtime_r(&now, &tm);
    uint32_t pt = pd_time(tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday, tm.tm_hour, tm.tm_min, tm.tm_sec);
    size = pd_build(db, (const uint8_t *)d.buf, d.len, d.marks, d.nmarks, pt, &pw, pdb, size);
    write_file(dir, name, (const char *)pdb, size);
    printf("%s/%s: %zu bytes, \"%s\", %d bookmarks\n", dir, name, size, db, d.nmarks);
    size_t tsize = wd_crlf_size(&d);
    char *crlf = malloc(tsize);
    size_t pos = 0, n, o = 0;
    while ((n = wd_crlf_next(&d, &pos, crlf + o, tsize - o)) > 0) {
        o += n;
    }
    wd_file_name(a.title, ".txt", name, sizeof(name));
    write_file(dir, name, crlf, o);
    printf("%s/%s: %zu bytes\n", dir, name, o);
    printf("text %zu bytes%s%s, Palm Doc %.0f%% of the text\n", d.len, d.cut ? ", cut at 512 KB" : "",
           whole ? "" : ", not whole (a fetch failed)", d.len ? 100.0 * (double)size / (double)d.len : 0.0);
    if (f.have) {
        free(f.x.text);
        free(f.x.sec);
    }
    free(crlf);
    free(pdb);
    free(m.m.work);
    free(m.m.ib);
    free(m.html);
    free(a.text);
    free(a.sec);
    return 0;
}

int main(int argc, char **argv)
{
    if (argc > 1 && !strcmp(argv[1], "pic")) {
        return picture(argc, argv);
    }
    if (argc > 1 && !strcmp(argv[1], "wikifeed")) {
        return wikifeed(argc, argv);
    }
    if (argc > 1 && !strcmp(argv[1], "wikidoc")) {
        return wikidoc(argc, argv);
    }
    if (argc > 1 && !strcmp(argv[1], "wiki")) {
        return wiki(argc, argv);
    }
    if (argc < 4) {
        fprintf(stderr, "usage: %s PAGE.html URL OUTDIR [go|proxy] [charset] [page KB]\n", argv[0]);
        return 2;
    }
    urlx_mode mode = argc > 4 && !strcmp(argv[4], "proxy") ? URLX_PROXY : URLX_GO;
    cs_kind cs = argc > 5 ? cs_from_name(argv[5], strlen(argv[5])) : CS_AUTO;
    int kb = argc > 6 ? atoi(argv[6]) : 30;
    int pic_width = argc > 7 ? atoi(argv[7]) : 0;
    FILE *fp = fopen(argv[1], "rb");
    if (!fp) {
        fprintf(stderr, "%s: %s\n", argv[1], strerror(errno));
        return 1;
    }
    mkdir(argv[3], 0755);

    static sink s;
    s.buf = malloc(OUT_MAX + 1);
    hf *f = malloc(sizeof(*f));
    hf_config c = {.mode = mode, .url = argv[2], .charset = cs, .out = out, .user = &s, .pictures = pic_width > 0,
                   .pic_width = pic_width};
    hf_init(f, &c);
    // 1 MB of raw HTML at most, fed in the sizes a TLS read gives.
    uint8_t chunk[4096];
    size_t raw = 0, n;
    bool cut = false;
    while ((n = fread(chunk, 1, sizeof(chunk), fp)) > 0) {
        if (raw + n > 1024 * 1024) {
            n = 1024 * 1024 - raw;
            cut = true;
        }
        hf_feed(f, chunk, n);
        raw += n;
        if (cut) {
            break;
        }
    }
    fclose(fp);
    hf_finish(f);
    // The note gives the cap that was hit, as on the device.
    int cut_kb = s.full ? OUT_MAX / 1024 : cut ? 1024 : 0;
    cut = cut || s.full;
    write_file(argv[3], "filtered.html", s.buf, s.len);

    // Same limit as the device: the page wrapper fits in what's left.
    size_t limit = (size_t)kb * 1024 - 1024;
    static ps_iter it;
    static ps_part part;
    int total = 0;
    ps_init(&it, s.buf, s.len, limit);
    while (ps_next(&it, &part)) {
        total++;
    }
    char *page = malloc((size_t)kb * 1024 + PS_PRE_MAX);
    const char *base = mode == URLX_GO ? "/go?p=1" : "http://192.168.250.1/go?p=1";
    char stats[4096];
    int sl = snprintf(stats, sizeof(stats), "%s\nraw %zu bytes, filtered %zu bytes (%.0f%%), %d parts of %d KB%s\n"
                      "title: %s\n", argv[2], raw, s.len, raw ? 100.0 * (double)s.len / (double)raw : 0.0, total,
                      kb, cut ? ", cut short" : "", hf_title(f));
    ps_init(&it, s.buf, s.len, limit);
    for (int i = 1; ps_next(&it, &part); i++) {
        size_t pl = ps_page(page, (size_t)kb * 1024 + PS_PRE_MAX, hf_title(f), s.buf, &part, i, total, base,
                            mode == URLX_GO, cut_kb);
        char name[32];
        snprintf(name, sizeof(name), "part-%d.html", i);
        write_file(argv[3], name, page, pl);
        if (sl < (int)sizeof(stats) - 64) {
            sl += snprintf(stats + sl, sizeof(stats) - (size_t)sl, "%s: %zu bytes%s\n", name, pl,
                           pl > (size_t)kb * 1024 ? " (over the limit)" : "");
        }
    }
    write_file(argv[3], "stats.txt", stats, (size_t)sl);
    fputs(stats, stdout);
    free(page);
    free(f);
    free(s.buf);
    return 0;
}
