// SPDX-License-Identifier: GPL-3.0-or-later
// Save to PDA: the PalmDOC compressor against a decompressor written here,
// the database layout (header, record list, record 0, bookmarks), the
// HTML to text reader, and whole articles from the saved replies.
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "check.h"
#include "palmdoc.h"
#include "wikidoc.h"

// --- A PalmDOC reader ---

// One record; SIZE_MAX if it is malformed or overflows cap.
static size_t decompress(const uint8_t *in, size_t n, uint8_t *out, size_t cap)
{
    size_t o = 0, i = 0;
    while (i < n) {
        uint8_t c = in[i++];
        if (c >= 1 && c <= 8) {
            if (i + c > n || o + c > cap) {
                return SIZE_MAX;
            }
            memcpy(out + o, in + i, c);
            i += c;
            o += c;
        } else if (c < 0x80) {
            if (o + 1 > cap) {
                return SIZE_MAX;
            }
            out[o++] = c;
        } else if (c >= 0xc0) {
            if (o + 2 > cap) {
                return SIZE_MAX;
            }
            out[o++] = ' ';
            out[o++] = c ^ 0x80;
        } else {
            if (i >= n) {
                return SIZE_MAX;
            }
            unsigned m = (((unsigned)c << 8) | in[i++]) & 0x3fff;
            size_t len = (m & 7) + 3, dist = m >> 3;
            if (!dist || dist > o || o + len > cap) {
                return SIZE_MAX;
            }
            for (; len; len--, o++) {
                out[o] = out[o - dist];
            }
        }
    }
    return o;
}

static unsigned rd16(const uint8_t *p)
{
    return (unsigned)p[0] << 8 | p[1];
}

static uint32_t rd32(const uint8_t *p)
{
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

typedef struct {
    char name[33];
    unsigned nrec, ntext;
    uint32_t len;
    uint8_t *text;
    size_t text_len;
    int nmarks;
    pd_mark marks[WD_MARKS_MAX];
    bool ok;
} pdb_read;

// Reads a whole database as a Doc reader would, checking its layout.
static void read_pdb(const uint8_t *p, size_t size, pdb_read *r)
{
    memset(r, 0, sizeof(*r));
    if (size < 78) {
        return;
    }
    memcpy(r->name, p, 32);
    r->name[32] = 0;
    CHECK(p[31] == 0);
    CHECK(!memcmp(p + 60, "TEXtREAd", 8));
    r->nrec = rd16(p + 76);
    CHECK(size >= 78 + 8 * r->nrec + 2);
    uint32_t off[1024];
    CHECK(r->nrec <= 1024);
    if (r->nrec > 1024 || r->nrec < 1) {
        return;
    }
    for (unsigned i = 0; i < r->nrec; i++) {
        off[i] = rd32(p + 78 + 8 * i);
        CHECK_EQ(rd32(p + 78 + 8 * i + 4) & 0xffffffu, i + 1);
        CHECK(off[i] >= 78 + 8 * r->nrec + 2 && off[i] <= size);
        if (i) {
            CHECK(off[i] > off[i - 1]);
        }
    }
    const uint8_t *h = p + off[0];
    CHECK_EQ(rd16(h), 2);
    CHECK_EQ(rd16(h + 10), 4096);
    CHECK_EQ(rd32(h + 12), 0);
    r->len = rd32(h + 4);
    r->ntext = rd16(h + 8);
    CHECK_EQ(r->ntext, (r->len + 4095) / 4096);
    CHECK(r->ntext < r->nrec);
    r->text = malloc(r->len + 1);
    bool ok = true;
    for (unsigned i = 1; i <= r->ntext && ok; i++) {
        size_t end = i + 1 < r->nrec ? off[i + 1] : size;
        size_t want = i < r->ntext ? 4096 : r->len - (i - 1) * 4096u;
        size_t got = decompress(p + off[i], end - off[i], r->text + r->text_len, r->len - r->text_len);
        ok = got == want;
        if (ok) {
            r->text_len += got;
        }
    }
    CHECK(ok);
    r->nmarks = (int)(r->nrec - 1 - r->ntext);
    for (int i = 0; i < r->nmarks && i < WD_MARKS_MAX; i++) {
        unsigned rec = 1 + r->ntext + (unsigned)i;
        size_t end = rec + 1 < r->nrec ? off[rec + 1] : size;
        CHECK_EQ(end - off[rec], 20);
        memcpy(r->marks[i].name, p + off[rec], 16);
        CHECK(r->marks[i].name[15] == 0);
        r->marks[i].off = rd32(p + off[rec] + 16);
    }
    r->ok = ok;
}

// --- Compressor ---

static uint32_t seed = 12345;

static uint32_t rnd(void)
{
    seed = seed * 1103515245u + 12345u;
    return seed >> 8;
}

static bool round_trip(const uint8_t *in, size_t n, size_t *csize)
{
    static pd_work w;
    static uint8_t c[4096 + 512 + 8], back[4096];
    size_t k = pd_compress(in, n, c, &w);
    if (csize) {
        *csize = k;
    }
    if (k > 4096 + 512 + 8) {
        return false;
    }
    size_t got = decompress(c, k, back, sizeof(back));
    return got == n && !memcmp(back, in, n);
}

static void make_text(uint8_t *b, size_t n)
{
    static const char *const words[] = {"the", "Palm", "handheld", "of", "and", "Canada", "was", "a", "in",
                                        "1996", "caf\xe9", "na\xefve", "\x93quoted\x94", "\x96", "\xfc" "ber"};
    size_t i = 0;
    while (i < n) {
        const char *wd = words[rnd() % (sizeof(words) / sizeof(words[0]))];
        for (const char *p = wd; *p && i < n; p++) {
            b[i++] = (uint8_t)*p;
        }
        if (i < n) {
            uint32_t r = rnd() % 20;
            b[i++] = r == 0 ? '\n' : r == 1 ? ',' : ' ';
        }
    }
}

static void test_compress(void)
{
    static uint8_t in[4096];
    size_t cs;
    // Sizes around the edges, empty to a whole record.
    static const size_t sizes[] = {0, 1, 2, 3, 4, 10, 11, 100, 2047, 2048, 2049, 4095, 4096};
    for (size_t s = 0; s < sizeof(sizes) / sizeof(sizes[0]); s++) {
        make_text(in, sizes[s]);
        CHECK(round_trip(in, sizes[s], &cs));
    }
    // Text compresses.
    make_text(in, 4096);
    CHECK(round_trip(in, 4096, &cs));
    CHECK(cs < 4096 * 3 / 4);
    // Random bytes, all values: no bigger than the worst case.
    for (int t = 0; t < 50; t++) {
        for (size_t i = 0; i < 4096; i++) {
            in[i] = (uint8_t)rnd();
        }
        CHECK(round_trip(in, 4096, &cs));
        CHECK(cs <= 4096 + 512 + 8);
    }
    // High bytes and the run codes 1 to 8, alone and in long runs.
    for (size_t i = 0; i < 4096; i++) {
        in[i] = (uint8_t)(i % 3 ? 0x80 + rnd() % 128 : 1 + rnd() % 8);
    }
    CHECK(round_trip(in, 4096, NULL));
    // Runs of spaces, a space before every kind of byte, repeats.
    memset(in, ' ', 4096);
    CHECK(round_trip(in, 4096, &cs));
    CHECK(cs < 900);
    for (size_t i = 0; i < 4096; i++) {
        in[i] = i % 2 ? (uint8_t)(i / 2) : ' ';
    }
    CHECK(round_trip(in, 4096, NULL));
    for (size_t i = 0; i < 4096; i++) {
        in[i] = (uint8_t)("abcabcabd"[i % 9]);
    }
    CHECK(round_trip(in, 4096, &cs));
    CHECK(cs < 1500);
    // Mixed: text with random stretches.
    for (int t = 0; t < 50; t++) {
        make_text(in, 4096);
        for (int k = 0; k < 20; k++) {
            size_t at = rnd() % 4000, n = rnd() % 64;
            for (size_t i = 0; i < n; i++) {
                in[at + i] = rnd() % 4 ? ' ' : (uint8_t)rnd();
            }
        }
        size_t n = 1 + rnd() % 4096;
        CHECK(round_trip(in, n, NULL));
    }
}

static void test_pdb(void)
{
    CHECK_EQ(pd_time(1970, 1, 1, 0, 0, 0), PD_PALM_EPOCH);
    CHECK_EQ(pd_time(2000, 3, 1, 0, 0, 0), 35124u * 86400u);
    CHECK_EQ(pd_time(1904, 1, 1, 1, 2, 3), 3723);
    CHECK_EQ(pd_time(1903, 1, 1, 0, 0, 0), 0);

    static uint8_t text[10000], out[16384];
    static pd_work w;
    make_text(text, sizeof(text));
    pd_mark marks[3] = {{0, "Top"}, {4096, "Second record"}, {9999, "Fifteen chars!!"}};
    size_t max = pd_max_size(sizeof(text), 3);
    CHECK(max <= sizeof(out));
    size_t n = pd_build("A name that is longer than thirty-one bytes", text, sizeof(text), marks, 3, 0x12345678,
                        &w, out, sizeof(out));
    CHECK(n > 0 && n < sizeof(text));
    static pdb_read r;
    read_pdb(out, n, &r);
    CHECK(r.ok);
    CHECK(!strcmp(r.name, "A name that is longer than thir"));
    CHECK_EQ(r.nrec, 1 + 3 + 3);
    CHECK_EQ(r.ntext, 3);
    CHECK_EQ(r.len, sizeof(text));
    CHECK(r.text_len == sizeof(text) && !memcmp(r.text, text, sizeof(text)));
    CHECK_EQ(r.nmarks, 3);
    CHECK(!strcmp(r.marks[1].name, "Second record") && r.marks[1].off == 4096);
    CHECK(!strcmp(r.marks[2].name, "Fifteen chars!!") && r.marks[2].off == 9999);
    CHECK_EQ(rd32(out + 36), 0x12345678);
    CHECK_EQ(rd32(out + 40), 0x12345678);
    CHECK_EQ(rd16(out + 32), 8);
    free(r.text);
    // Exactly one record, and no bookmarks.
    n = pd_build("x", text, 4096, NULL, 0, 0, &w, out, sizeof(out));
    read_pdb(out, n, &r);
    CHECK(r.ok && r.nrec == 2 && r.ntext == 1 && r.nmarks == 0 && !strcmp(r.name, "x"));
    free(r.text);
    // Too small a buffer.
    CHECK_EQ(pd_build("x", text, sizeof(text), marks, 3, 0, &w, out, 5000), 0);
    CHECK_EQ(pd_build("x", text, sizeof(text), marks, 3, 0, &w, out, 50), 0);
}

// --- HTML to text ---

static char tb[4096 + WD_SLACK];

static const char *as_text(const char *html)
{
    static wd_doc d;
    wd_init(&d, tb, sizeof(tb), NULL, 0);
    wd_html(&d, html, strlen(html));
    wd_end(&d);
    tb[d.len] = 0;
    return tb;
}

static bool text_is(const char *html, const char *want)
{
    const char *got = as_text(html);
    if (strcmp(got, want)) {
        fprintf(stderr, "  for: %s\n  got: [%s]\n want: [%s]\n", html, got, want);
        return false;
    }
    return true;
}

static void test_text(void)
{
    CHECK(text_is("<p>Hello <b>world</b> &amp; <i>you</i></p>\n<p>Two\nlines</p>\n", "Hello world & you\n\nTwo lines\n"));
    CHECK(text_is("<p>A <a href=\"https://en.wikipedia.org/wiki/B\">link</a>.</p>", "A link.\n"));
    CHECK(text_is("<ul>\n<li>one</li>\n<li>two\n<ul>\n<li>deep</li>\n</ul>\n</li>\n</ul>\n<p>after</p>",
                  "- one\n- two\n  - deep\n\nafter\n"));
    CHECK(text_is("<ol><li>a</li><li>b</li></ol>", "1. a\n2. b\n"));
    CHECK(text_is("<h3>Caf\xe9 \x9a\xff</h3>\n<p>x</p><h4>Sub</h4><p>y</p>", "CAF\xc9 \x8a\x9f\n\nx\n\nSub\n\ny\n"));
    CHECK(text_is("<h2>Title</h2><h3>Sec</h3><h4>Sub</h4><h5>Deep</h5><h6>Six</h6><h1>One</h1>",
                  "TITLE\n\nSEC\n\nSub\n\nDeep\n\nSix\n\nOne\n"));
    CHECK(text_is("<table border=\"1\">\n<tr><th>A</th><th>B</th></tr>\n<tr><td></td><td>2</td><td> 3 </td></tr>\n</table>",
                  "A, B\n2, 3\n"));
    CHECK(text_is("<p>a&nbsp;b &#233; &#x41; &lt;x&gt; &quot;q&quot; &bogus; & c</p>", "a b \xe9 A <x> \"q\" &bogus; & c\n"));
    CHECK(text_is("<p>x<br>y<br>\nz</p>", "x\ny\nz\n"));
    CHECK(text_is("<pre>a  b\n c</pre>", "a  b\n c\n"));
    CHECK(text_is("<dl><dt>Term</dt><dd>Meaning</dd></dl>", "Term\n  Meaning\n"));
    CHECK(text_is("<p><img src=\"x\" alt=\"Picture\"></p><p>  </p><p>t</p>", "t\n"));
    CHECK(text_is("", ""));

    // Cut, with the note in the slack.
    static char small[600];
    wd_doc d;
    wd_init(&d, small, sizeof(small), NULL, 0);
    for (int i = 0; i < 20; i++) {
        wd_html(&d, "<p>Some text here.</p>", 22);
    }
    CHECK(d.cut);
    wd_end(&d);
    CHECK(d.len <= sizeof(small));
    CHECK(d.len > 30 && !memcmp(small + d.len - 30, "512 KB of text at most.)\n", 25) == 0);
    CHECK(d.len > 2 && small[d.len - 1] == '\n' && small[d.len - 2] == ')');

    // CRLF.
    wd_init(&d, tb, sizeof(tb), NULL, 0);
    wd_html(&d, "<p>a</p><p>b<br>c</p>", 21);
    wd_end(&d);
    CHECK_EQ(wd_crlf_size(&d), d.len + 4);
    char out[64];
    size_t pos = 0, k, total = 0;
    char all[64];
    while ((k = wd_crlf_next(&d, &pos, out, 3)) > 0) {
        memcpy(all + total, out, k);
        total += k;
    }
    all[total] = 0;
    CHECK(!strcmp(all, "a\r\n\r\nb\r\nc\r\n"));

    // Names.
    char name[64];
    wd_file_name("Palm (PDA)", ".pdb", name, sizeof(name));
    CHECK(!strcmp(name, "Palm_PDA.pdb"));
    wd_file_name("Qu\xc3\xa9" "bec City", ".txt", name, sizeof(name));
    CHECK(!strcmp(name, "Quebec_City.txt"));
    wd_file_name("!!!", ".pdb", name, sizeof(name));
    CHECK(!strcmp(name, "Article.pdb"));
    wd_file_name("List of Canadian provinces and territories by area", ".pdb", name, sizeof(name));
    CHECK(!strcmp(name, "List_of_Canadian_provinc.pdb"));
    wd_file_name("\xe6\x97\xa5\xe6\x9c\xac", ".pdb", name, sizeof(name));
    CHECK(!strcmp(name, "Article.pdb"));
    char db[PD_NAME_MAX + 1];
    wd_db_name("Qu\xc3\xa9" "bec", db);
    CHECK(!strcmp(db, "Qu\xe9" "bec"));
    wd_db_name("List of Canadian provinces and territories by area", db);
    CHECK(strlen(db) == 31 && !strncmp(db, "List of Canadian provinces~", 27));
    for (int i = 27; i < 31; i++) {
        CHECK((db[i] >= '0' && db[i] <= '9') || (db[i] >= 'a' && db[i] <= 'f'));
    }
    // Titles sharing their first 31 bytes get their own names.
    char db2[PD_NAME_MAX + 1];
    wd_db_name("List of Canadian provinces and territories by population", db2);
    CHECK(strlen(db2) == 31 && !strncmp(db2, db, 27) && strcmp(db2, db));
    wd_db_name("List of Canadian provinces and territories by area", db2);
    CHECK(!strcmp(db2, db));
    // 31 bytes exactly stay as they are, 32 are cut.
    wd_db_name("abcdefghijklmnopqrstuvwxyz01234", db);
    CHECK(!strcmp(db, "abcdefghijklmnopqrstuvwxyz01234"));
    wd_db_name("abcdefghijklmnopqrstuvwxyz012345", db);
    CHECK(strlen(db) == 31 && !strncmp(db, "abcdefghijklmnopqrstuvwxyz~", 27));
    // Accents count as one byte in Windows-1252.
    wd_db_name("\xc3\x89" "bcdefghijklmnopqrstuvwxyz01234", db);
    CHECK(!strcmp(db, "\xc9" "bcdefghijklmnopqrstuvwxyz01234"));
}

// --- Whole articles ---

static char *load(const char *name, size_t *len)
{
    char path[256];
    snprintf(path, sizeof(path), "fixtures/wiki/%s", name);
    FILE *f = fopen(path, "rb");
    if (!f) {
        fprintf(stderr, "can't open %s\n", path);
        *len = 0;
        return NULL;
    }
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    char *buf = malloc((size_t)n + 1);
    *len = fread(buf, 1, (size_t)n, f);
    buf[*len] = 0;
    fclose(f);
    return buf;
}

static void *grow(void *p, size_t n)
{
    return realloc(p, n);
}

static bool read_article(const char *name, wa_article *a, size_t text_max)
{
    size_t len;
    char *data = load(name, &len);
    wa_article_init(a, grow, text_max);
    bool ok = data && jx_feed(&a->j, (const uint8_t *)data, len) && jx_finish(&a->j);
    free(data);
    wa_locate(a);
    return ok;
}

static char work[1 << 20], ibb[16384], html[1 << 18];
static char text[WD_TEXT_MAX + WD_SLACK];
static pd_mark marks[WD_MARKS_MAX];
static wd_mem mem = {.m = {.work = work, .wsize = sizeof(work), .ib = ibb, .ibsize = sizeof(ibb)},
                     .html = html, .hsize = sizeof(html)};

static int fetched, fetch_fail_at;

static bool fetch(void *user, const wa_article *a, int k, const char **s, size_t *n)
{
    (void)user;
    static char buf[256];
    if (k == fetch_fail_at) {
        return false;
    }
    fetched++;
    snprintf(buf, sizeof(buf), "== %s ==\nFetched '''text''' for section %d.\n", a->sec[k - 1].line, k);
    *s = buf;
    *n = strlen(buf);
    return true;
}

static void upper_str(char *s)
{
    for (; *s; s++) {
        if (*s >= 'a' && *s <= 'z') {
            *s -= 0x20;
        }
    }
}

// The article's text: clean, every bookmark on its heading, and the same
// after a trip through a database.
static void check_doc(const wa_article *a, const wd_doc *d)
{
    char *t = d->buf;
    t[d->len] = 0;
    size_t tl = strlen(a->title);
    CHECK(!strncmp(t, a->title, tl) && t[tl] == '\n');
    CHECK(strstr(t, "<") == NULL || strstr(t, "<b>") == NULL);
    CHECK(strstr(t, "[[") == NULL && strstr(t, "{{") == NULL && strstr(t, "''") == NULL);
    CHECK(strstr(t, "\n\n\n") == NULL);
    CHECK(memchr(t, '\x01', d->len) == NULL && memchr(t, '\r', d->len) == NULL);
    CHECK(strstr(t, "href") == NULL && strstr(t, "&amp;") == NULL);
    int shown = 0;
    for (int k = 1; k <= a->nsec; k++) {
        shown += !a->sec[k - 1].hidden;
    }
    CHECK_EQ(d->nmarks, shown);
    for (int i = 0; i < d->nmarks; i++) {
        const pd_mark *m = &d->marks[i];
        CHECK(m->off < d->len && t[m->off - 1] == '\n' && t[m->off - 2] == '\n');
        char a1[16], b1[16];
        size_t ml = strlen(m->name);
        memcpy(a1, m->name, ml + 1);
        memcpy(b1, t + m->off, ml);
        b1[ml] = 0;
        upper_str(a1);
        upper_str(b1);
        if (strcmp(a1, b1)) {
            fprintf(stderr, "  mark %d [%s] at [%.20s]\n", i, m->name, t + m->off);
            CHECK(false);
        }
        if (i) {
            CHECK(m->off > d->marks[i - 1].off);
        }
    }
    static uint8_t pdb[700 * 1024];
    static pd_work w;
    char db[PD_NAME_MAX + 1];
    wd_db_name(a->title, db);
    size_t need = pd_max_size(d->len, d->nmarks);
    CHECK(need <= sizeof(pdb));
    size_t n = pd_build(db, (const uint8_t *)d->buf, d->len, d->marks, d->nmarks, 0, &w, pdb, sizeof(pdb));
    CHECK(n > 0 && n < d->len);
    static pdb_read r;
    read_pdb(pdb, n, &r);
    CHECK(r.ok && r.text_len == d->len && !memcmp(r.text, d->buf, d->len));
    CHECK(!strcmp(r.name, db));
    CHECK_EQ(r.nmarks, d->nmarks);
    for (int i = 0; i < r.nmarks && i < d->nmarks; i++) {
        CHECK(r.marks[i].off == d->marks[i].off && !strcmp(r.marks[i].name, d->marks[i].name));
    }
    free(r.text);
}

static void test_articles(void)
{
    static wa_article a;
    wp_ctx c = {.mode = URLX_GO, .lang = "en"};
    wd_doc d;
    static const char *const files[] = {"article-short.json", "article-table.json", "article-math.json"};
    for (size_t f = 0; f < sizeof(files) / sizeof(files[0]); f++) {
        CHECK(read_article(files[f], &a, 768 * 1024));
        mem.m.wsize = sizeof(work);
        wa_mem wm = mem.m;
        wm.wsize = wt_work_size(WA_EMPTY_MAX);
        wa_mark_empty(&a, &c, &wm);
        wd_init(&d, text, sizeof(text), marks, WD_MARKS_MAX);
        fetched = 0;
        CHECK(wd_article(&d, &a, &c, &mem, fetch, NULL));
        CHECK_EQ(fetched, 0);
        CHECK(!d.cut);
        check_doc(&a, &d);
        if (f == 0) {
            text[d.len] = 0;
            // Palm (device line): lead, then the infobox lines, then the sections.
            const char *dev = strstr(text, "Developer: ");
            const char *hist = strstr(text, "\nHISTORY\n");
            CHECK(dev && hist && dev < hist);
            CHECK(strstr(text, "\nInitial development\n") != NULL);
        }
        if (f == 1) {
            text[d.len] = 0;
            CHECK(strstr(text, ", ") != NULL);
        }
        free(a.text);
        free(a.sec);
    }
    // Cut short: the sections past the cut are fetched.
    CHECK(read_article("article-short.json", &a, 6000));
    CHECK(a.cut);
    wd_init(&d, text, sizeof(text), marks, WD_MARKS_MAX);
    fetched = 0;
    fetch_fail_at = -1;
    CHECK(wd_article(&d, &a, &c, &mem, fetch, NULL));
    CHECK(fetched > 0);
    text[d.len] = 0;
    CHECK(strstr(text, "Fetched text for section") != NULL);
    check_doc(&a, &d);
    // A fetch that fails ends it with a note.
    wd_init(&d, text, sizeof(text), marks, WD_MARKS_MAX);
    fetch_fail_at = a.nsec;
    CHECK(!wd_article(&d, &a, &c, &mem, fetch, NULL));
    text[d.len] = 0;
    CHECK(strstr(text, "couldn't be fetched.)\n") != NULL);
    free(a.text);
    free(a.sec);
    // Over 512 KB: cut with the note.
    static char big[300 * 1024];
    size_t bl = 0;
    while (bl + 64 < sizeof(big)) {
        bl += (size_t)snprintf(big + bl, sizeof(big) - bl, "Line %zu of a long section, with words.\n\n", bl);
    }
    // Headings as the converter makes them: level 2 in upper case,
    // level 3 and deeper as they are, the title as it is.
    {
        static char hb[4096];
        const char *wt = "x\n== Early life ==\ny\n=== Youth ===\nz\n==== Later ====\nw\n";
        wd_init(&d, hb, sizeof(hb), NULL, 0);
        wd_title(&d, "Some Title");
        wd_section(&d, 1, wt, strlen(wt), &c, &mem);
        wd_end(&d);
        hb[d.len] = 0;
        CHECK(!strcmp(hb, "Some Title\n\nx\n\nEARLY LIFE\n\ny\n\nYouth\n\nz\n\nLater\n\nw\n"));
    }
    static char small[64 * 1024 + WD_SLACK];
    wd_init(&d, small, sizeof(small), marks, WD_MARKS_MAX);
    wd_section(&d, 1, big, bl, &c, &mem);
    CHECK(d.cut);
    wd_end(&d);
    CHECK(d.len <= sizeof(small) && d.len > 64 * 1024);
}

static void test_links(void)
{
    wp_route r;
    wp_route_url("https://en.wikipedia.org/wiki/Palm_(PDA)?pollen_save=pdb", &r);
    CHECK(r.kind == WR_ARTICLE && r.save == 'p' && !strcmp(r.text, "Palm (PDA)") && !r.section && !r.full);
    wp_route_url("http://fr.m.wikipedia.org/wiki/Canada?pollen_save=txt", &r);
    CHECK(r.kind == WR_ARTICLE && r.save == 't' && !strcmp(r.lang, "fr"));
    wp_route_url("https://en.wikipedia.org/wiki/Canada?pollen_save=doc", &r);
    CHECK(r.kind == WR_NONE);
    wp_route_url("https://en.wikipedia.org/wiki/Canada?pollen_save=pdbx", &r);
    CHECK(r.kind == WR_NONE);
    wp_route_url("https://en.wikipedia.org/wiki/Canada?pollen_section=2", &r);
    CHECK(r.kind == WR_ARTICLE && !r.save);
    char url[URLX_MAX];
    CHECK(wa_save_url("en", "Palm (PDA)", false, url, sizeof(url)));
    CHECK(!strcmp(url, "https://en.wikipedia.org/wiki/Palm_(PDA)?pollen_save=pdb"));
    CHECK(wa_save_url("de", "Kanada", true, url, sizeof(url)));
    CHECK(!strcmp(url, "https://de.wikipedia.org/wiki/Kanada?pollen_save=txt"));

    // On the first page and the section pages, after Other languages.
    static wa_article a;
    CHECK(read_article("article-short.json", &a, 768 * 1024));
    static char page[1 << 17];
    wp_ctx c = {.mode = URLX_GO, .lang = "en"};
    wp_buf b;
    wp_buf_init(&b, page, sizeof(page));
    wa_first_page(&a, &c, NULL, false, &mem.m, &b);
    const char *ol = strstr(page, "Other languages</a><br>\nSave: <a href=\"");
    CHECK(ol != NULL);
    CHECK(strstr(page, "pollen_save=pdb\">Palm Doc</a> | <a href=\"") != NULL);
    CHECK(strstr(page, "pollen_save=txt\">Text</a>") != NULL);
    const char *s;
    size_t n;
    CHECK(wa_section_text(&a, 1, &s, &n));
    wp_buf_init(&b, page, sizeof(page));
    wa_section_page(&a, 1, s, n, &c, false, &mem.m, &b);
    CHECK(strstr(page, ">Palm Doc</a> | ") != NULL);
    free(a.text);
    free(a.sec);
}

void test_wikidoc(void)
{
    test_links();
    test_compress();
    test_pdb();
    test_text();
    test_articles();
}
