// SPDX-License-Identifier: GPL-3.0-or-later
// The web proxy on the PC: runs a saved page through the HTML filter,
// charset conversion and page split as Pollen would, and writes the parts
// to a folder to look at; or turns a picture into the GIF the PDA gets.
//
// proxytool PAGE.html URL OUTDIR [go|proxy] [charset] [page KB] [picture width, 0 for off]
// proxytool pic PICTURE OUT.gif [grey|colour] [width]
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include "htmlfilter.h"
#include "pagesplit.h"
#include "picture.h"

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

int main(int argc, char **argv)
{
    if (argc > 1 && !strcmp(argv[1], "pic")) {
        return picture(argc, argv);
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
