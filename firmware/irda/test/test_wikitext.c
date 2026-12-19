// SPDX-License-Identifier: GPL-3.0-or-later
// Wikipedia articles: the wikitext converter on small cases, and the
// article pages from saved real replies (fixtures/wiki/article-*,
// trimmed), Retry-After and the article addresses.
#include <stdlib.h>
#include <string.h>
#include "check.h"
#include "httpx.h"
#include "wikiart.h"

static char work[1 << 20], outb[1 << 16], ibb[8192];
static wp_buf ib;

// The converter's output for src, in go mode for "en".
static const char *conv(const char *src, bool captions)
{
    static wp_ctx c = {.mode = URLX_GO, .lang = "en"};
    wt_opts o = {.c = &c, .captions = captions};
    wp_buf b;
    wp_buf_init(&b, outb, sizeof(outb));
    wp_buf_init(&ib, ibb, sizeof(ibb));
    wt_convert(src, strlen(src), &o, work, sizeof(work), &b, &ib);
    return outb;
}

// Whether the converter's output for src has want in it; says what came if not.
static bool has(const char *src, const char *want)
{
    const char *got = conv(src, false);
    if (!strstr(got, want)) {
        fprintf(stderr, "convert [%s]: want [%s], got [%s]\n", src, want, got);
        return false;
    }
    return true;
}

static bool lacks(const char *src, const char *bad)
{
    const char *got = conv(src, false);
    if (strstr(got, bad)) {
        fprintf(stderr, "convert [%s]: [%s] left in [%s]\n", src, bad, got);
        return false;
    }
    return true;
}

static void test_inline(void)
{
    CHECK(has("a '''b ''c'' d''' e", "<p>a <b>b <i>c</i> d</b> e</p>"));
    CHECK(has("''x '''y''' z''", "<i>x <b>y</b> z</i>"));
    CHECK(has("'''''both''''' x", "both"));
    CHECK(lacks("'''''both''''' x", "''"));
    CHECK(has("''open\nnext", "<i>open</i>"));
    CHECK(has("[[Foo]] x", "<a href=\"/go?u=https://en.wikipedia.org/wiki/Foo\">Foo</a>"));
    CHECK(has("[[Foo bar|the bar]]s", "wiki/Foo_bar\">the bars</a>"));
    CHECK(has("[[foo#x|y]]", "wiki/Foo\">y</a>"));
    CHECK(has("[[Paris, Texas|]]", ">Paris</a>"));
    CHECK(has("[http://example.com Example] and [http://example.com/x]", ">Example</a>"));
    CHECK(has("[http://example.com/x]", ">[link]</a>"));
    CHECK(has("[[File:X.jpg|thumb|A cap]] text [[Category:Z]]", "<p>text </p>"));
    CHECK(lacks("[[File:X.jpg|thumb|A [[cap]]]] text [[Category:Z]] [[:fr:Paris]]x", "cap"));
    CHECK(lacks("x [[fr:Paris]]", "Paris"));
    CHECK(has("[[wikt:word|a word]]", "a word"));
    CHECK(has("a &amp; b &mdash; c &#65;", "a &amp; b \x97 c A"));
    CHECK(has("x<br />y", "x<br>y"));
    CHECK(has("H<sub>2</sub>O and x<sup>2</sup>", "H2O and x\xb2"));
    CHECK(has("<span style=\"x\">kept</span> <small>s</small>", "kept s"));
}

static void test_drops(void)
{
    CHECK(has("a<ref>x</ref>b<ref name=q/>c<ref name=\"r\">y</ref>d<ref group=n>[[z]]</ref>e", "<p>abcde</p>"));
    CHECK(has("a{{sfn|A|2000}}{{efn|note}}{{citation needed|date=May 2020}}b", "<p>ab</p>"));
    CHECK(has("a<!-- hidden -->b<!-- never closed", "<p>ab</p>"));
    CHECK(has("a<references />b", "ab"));
    CHECK(has("x {{a|{{b|c}}|d}} y", "<p>x  y</p>"));
    CHECK(has("__NOTOC__a__TOC__", "a"));
    CHECK(lacks("__NOTOC__a", "__"));
    CHECK(has("<nowiki>[[x]] ''y''</nowiki>", "[[x]] ''y''"));
    CHECK(has("<gallery>\nA.jpg|cap\n</gallery>z", "z"));
    CHECK(lacks("<gallery>\nA.jpg|cap\n</gallery>z", "cap"));
    CHECK(has("<pre>a  b\n c</pre>", "<pre>a  b\n c</pre>"));
}

static void test_templates(void)
{
    CHECK(has("{{nowrap|a b}}", "a b"));
    CHECK(has("{{lang|fr|caf\xc3\xa9}}", "caf\xe9"));
    CHECK(has("{{langx|de|Haus}}", "Haus"));
    CHECK(has("{{native phrase|la|A mari usque ad mare}}", "A mari usque ad mare"));
    CHECK(has("{{convert|5|km}}", "5 km"));
    CHECK(has("{{cvt|3|mi}}", "3 mi"));
    CHECK(has("{{convert|5|to|10|km|mi}}", "5 to 10 km"));
    CHECK(has("{{birth date|1950|5|3}}", "May 3, 1950"));
    CHECK(has("{{birth date and age|1950|5|3|df=y}}", "3 May 1950"));
    CHECK(has("{{death date and age|2001|12|31|1950|5|3}}", "December 31, 2001"));
    CHECK(has("{{start date|1999}}", "1999"));
    CHECK(has("{{circa|1900}} {{c.|1500}}", "c. 1900 c. 1500"));
    CHECK(has("{{sic|teh}}", "teh [sic]"));
    CHECK(has("{{sic|teh|hide=y}}x", "tehx"));
    CHECK(has("{{as of|2020}}", "As of 2020"));
    CHECK(has("{{ipa|/x/}}", "/x/"));
    CHECK(has("{{mvar|x}}", "<i>x</i>"));
    CHECK(has("{{small|s}} {{big|b}} {{smallcaps|sc}}", "s b sc"));
    CHECK(has("{{nbsp}}{{ndash}}{{mdash}}", "\xa0\x96\x97"));
    CHECK(has("{{sup|2}} {{sup|n}}", "\xb2 ^n"));
    CHECK(has("{{hlist|a|b|c}}", "a, b, c"));
    CHECK(has("{{flatlist|\n* a\n* b\n}}", "a, b"));
    CHECK(has("{{abbr|NA|North America}}", "NA"));
    CHECK(has("x{{snd}}y", "x \x96 y"));
    CHECK(has("{{code|int x}}", "int x"));
    CHECK(has("{{!}}", "|"));
    CHECK(has("{{unknown template|x}}z", "<p>z</p>"));
}

static void test_infobox(void)
{
    const char *src = "{{Infobox person\n| name = Bob\n| image = x.jpg\n| caption = Bob in 1990\n"
                      "| birth_date = {{birth date|1950|5|3}}\n| occupation = [[Writer]]<br>painter\n"
                      "| area_km2 = 5\n| website = {{URL|example.com}}\n}}\nBob is a writer.";
    const char *got = conv(src, false);
    CHECK(strstr(got, "<p>Bob is a writer.</p>") != NULL);
    CHECK(strstr(got, "Infobox") == NULL);
    CHECK(strstr(ibb, "<b>Birth date</b>: May 3, 1950<br>") != NULL);
    CHECK(strstr(ibb, "<b>Occupation</b>: <a href=\"/go?u=https://en.wikipedia.org/wiki/Writer\">Writer</a>, painter") !=
          NULL);
    CHECK(strstr(ibb, "<b>Area km2</b>: 5") != NULL);
    CHECK(strstr(ibb, "x.jpg") == NULL && strstr(ibb, "1990") == NULL);
    // At most WT_INFOBOX_LINES lines.
    char big[4096] = "{{Infobox thing\n";
    for (int i = 0; i < 30; i++) {
        snprintf(big + strlen(big), sizeof(big) - strlen(big), "| field%d = v%d\n", i, i);
    }
    strcat(big, "}}");
    conv(big, false);
    int lines = 0;
    for (const char *p = strstr(ibb, "<br>"); p; p = strstr(p + 4, "<br>")) {
        lines++;
    }
    CHECK_EQ(lines, WT_INFOBOX_LINES);
    // Label and data pairs.
    conv("{{Infobox\n| label1 = Born\n| data1 = 1900\n}}", false);
    CHECK(strstr(ibb, "<b>Born</b>: 1900") != NULL);
}

static void test_blocks(void)
{
    CHECK(has("== H2 ==\ntext\n=== H3 ===\n----\nx", "<h3>H2</h3>\n<p>text</p>\n<h4>H3</h4>\n<hr>\n<p>x</p>"));
    const char *got = conv("* one\n** two\n# n1\n#: more\n; term : def\n: indent", false);
    CHECK(strstr(got, "<ul><li>one<ul><li>two</li>") != NULL);
    CHECK(strstr(got, "<ol><li>n1<dl><dd>more</dd>") != NULL);
    CHECK(strstr(got, "<dt>term </dt>") != NULL && strstr(got, "<dd>indent</dd>") != NULL);
    CHECK(has("one\n\ntwo", "<p>one</p>\n<p>two</p>"));
    // A simple table stays a table; a wide one becomes lines.
    got = conv("{| class=\"wikitable\"\n|+ Cap\n! A !! B\n|-\n| 1 || 2\n|-\n| 3\n| 4\n|}", false);
    CHECK(strstr(got, "<p><b>Cap</b></p>") != NULL);
    CHECK(strstr(got, "<table border=\"1\">") != NULL);
    CHECK(strstr(got, "<tr><th>A</th><th>B</th></tr>") != NULL);
    CHECK(strstr(got, "<tr><td>3</td><td>4</td></tr>") != NULL);
    CHECK(has("{|\n| a || b || c || d || e || f || g\n|}", "<p>a, b, c, d, e, f, g</p>"));
    got = conv("{|\n|\n{|\n| in || side\n|}\n| out\n|}", false);
    CHECK(strstr(got, "in") && strstr(got, "out") && !strstr(got, "{|") && !strstr(got, "<table"));
    CHECK(has("{| style=\"x\"\n| align=\"left\" | v\n|}", "<td>v</td>"));
}

static void test_math(void)
{
    char m[256];
    CHECK(wt_math("a^2 + b^2 = c^2", 15, m, sizeof(m)) && !strcmp(m, "a\xc2\xb2 + b\xc2\xb2 = c\xc2\xb2"));
    CHECK(wt_math("\\frac{1}{2}\\times 3", 19, m, sizeof(m)) && !strcmp(m, "\xc2\xbd\xc3\x97 3"));
    CHECK(wt_math("\\frac{a}{b}", 11, m, sizeof(m)) && !strcmp(m, "a/b"));
    CHECK(wt_math("90^\\circ", 8, m, sizeof(m)) && !strcmp(m, "90\xc2\xb0"));
    CHECK(wt_math("x \\le y", 7, m, sizeof(m)) && !strcmp(m, "x <= y"));
    CHECK(!wt_math("\\sqrt{x}", 8, m, sizeof(m)));
    CHECK(!wt_math("\\int_0^1 f", 10, m, sizeof(m)));
    CHECK(has("area <math>a^2 + b^2 = c^2</math>.", "area a\xb2 + b\xb2 = c\xb2."));
    CHECK(has("<math>\\sqrt{x}</math>", "<code>\\sqrt{x}</code>"));
    CHECK(has("x\n<math display=\"block\">a^2</math>\ny", "<br>a\xb2<br>"));
    CHECK(has("<chem>H2O</chem>", "<code>H2O</code>"));
}

static void test_captions(void)
{
    const char *got = conv("[[File:X.jpg|thumb|A [[cap]] here]]\nText.", true);
    CHECK(strstr(got, "<i>Picture: A <a href=\"/go?u=https://en.wikipedia.org/wiki/Cap\">cap</a> here</i>") != NULL);
    got = conv("[[File:X.jpg|thumb|A cap]]\nText.", false);
    CHECK(strstr(got, "cap") == NULL);
}

// Templates that wrap text a sentence needs.
static void test_text_templates(void)
{
    CHECK(has("* {{Official website|https://www.canada.ca/}} of the Government of Canada",
              "<li><a href=\"/go?u=https://www.canada.ca/\">Official website</a> of the Government of Canada</li>"));
    CHECK(has("{{official website|www.gc.ca|The government}}", "<a href=\"/go?u=https://www.gc.ca\">The government</a>"));
    CHECK(has("{{Official website|url=https://a.ca/x|name=A's site}}", "<a href=\"/go?u=https://a.ca/x\">A's site</a>"));
    CHECK(has("See {{URL|https://www.example.com/path}}.", ">www.example.com</a>."));
    CHECK(has("See {{URL|example.org|Example ''site''}}.", "<a href=\"/go?u=https://example.org\">Example <i>site</i></a>."));
    CHECK(has("{{Plain link|http://x.org/a|X}}", "<a href=\"/go?u=http://x.org/a\">X</a>"));
    // Wikidata's address, or none that works: left out.
    CHECK(has("a {{Official website}} b", "<p>a  b</p>"));
    CHECK(has("a {{URL|not a url}} b", "<p>a  b</p>"));
    CHECK(has("European ({{Percentage | 19062115 | 36328475 | 1}}), other", "European (52.5%), other"));
    CHECK(has("{{percentage|1|3}} and {{percentage|2|3|2}}", "33% and 66.67%"));
    CHECK(has("{{Percentage|1|0}}x", "<p>x</p>"));
    CHECK(has("over {{formatnum:960000}} arrivals and {{formatnum:1234567.5}}", "over 960,000 arrivals and 1,234,567.5"));
    CHECK(has("{{formatnum:12}} {{formatnum:-1000}} {{formatnum:abc}}.", "12 -1,000 ."));
    CHECK(has("approximately {{US$|2.32&nbsp;trillion|link=yes}}.", "approximately US$2.32\xa0trillion."));
    CHECK(has("meaning {{gloss|village}} or {{gloss|settlement}}.", "meaning 'village' or 'settlement'."));
    CHECK(has("the {{Not a typo|sovereigntist}} party", "the sovereigntist party"));
}

// --- Article replies ---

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

static bool feed(jx *j, const char *data, size_t len, size_t chunk)
{
    for (size_t i = 0; i < len; i += chunk) {
        size_t n = len - i < chunk ? len - i : chunk;
        if (!jx_feed(j, (const uint8_t *)data + i, n)) {
            return false;
        }
    }
    return jx_finish(j);
}

static void *grow(void *p, size_t n)
{
    return realloc(p, n);
}

static bool read_article(const char *name, wa_article *a, size_t text_max, size_t chunk)
{
    size_t len;
    char *data = load(name, &len);
    wa_article_init(a, grow, text_max);
    bool ok = data && feed(&a->j, data, len, chunk);
    free(data);
    wa_locate(a);
    return ok;
}

static void free_article(wa_article *a)
{
    free(a->text);
    free(a->sec);
}

static wa_article art;
static char page[1 << 17];
static wa_mem mem = {.work = work, .wsize = sizeof(work), .ib = ibb, .ibsize = sizeof(ibb)};

static void test_article_short(void)
{
    // "Palm (PDA)" redirects to "Palm (device line)".
    CHECK(read_article("article-short.json", &art, 768 * 1024, 7));
    CHECK(!strcmp(art.title, "Palm (device line)"));
    CHECK(!strcmp(art.from, "Palm (PDA)"));
    CHECK(!art.error[0] && !art.cut);
    CHECK_EQ(art.nsec, 3);
    CHECK(!strcmp(art.sec[1].line, "Initial development") && art.sec[1].level == 3);
    for (int i = 0; i < art.nsec; i++) {
        CHECK(art.sec[i].off != WA_NOOFF && art.text[art.sec[i].off] == '=');
    }
    const char *s;
    size_t n;
    CHECK(wa_section_text(&art, 0, &s, &n) && n && s == art.text);
    CHECK(wa_section_text(&art, 2, &s, &n) && !strncmp(s, "===Initial development===", 25));
    wp_ctx c = {.mode = URLX_GO, .lang = "en"};
    wp_buf b;
    wp_buf_init(&b, page, sizeof(page));
    wa_first_page(&art, &c, "https://upload.wikimedia.org/x.jpg", false, &mem, &b);
    CHECK(!strcmp(b.title, "Palm (device line)"));
    CHECK(strstr(page, "<h2>Palm (device line)</h2>") != NULL);
    CHECK(strstr(page, "<img src=") != NULL);
    CHECK(strstr(page, "<h3>Contents</h3>") != NULL);
    CHECK(strstr(page, "wiki/Palm_(device_line)?pollen_section=3\"") != NULL);
    CHECK(strstr(page, "pollen_langs=1") != NULL);
    CHECK(strstr(page, "{{") == NULL && strstr(page, "[[") == NULL && strstr(page, "''") == NULL);
    CHECK(!b.full);
    wp_buf_init(&b, page, sizeof(page));
    CHECK(wa_section_text(&art, 2, &s, &n));
    wa_section_page(&art, 2, s, n, &c, true, &mem, &b);
    CHECK(!strcmp(b.title, "Palm (device line): Initial development"));
    CHECK(strstr(page, "pollen_section=1\"") != NULL && strstr(page, "pollen_section=3\"") != NULL);
    CHECK(strstr(page, "{{") == NULL && strstr(page, "[[") == NULL && strstr(page, "<ref") == NULL);
    free_article(&art);
    // Cut short: the sections past the cut aren't in the text.
    CHECK(read_article("article-short.json", &art, 6000, 512));
    CHECK(art.cut);
    CHECK(wa_section_text(&art, 0, &s, &n));
    CHECK(!wa_section_text(&art, 3, &s, &n));
    free_article(&art);
}

static void test_article_table(void)
{
    CHECK(read_article("article-table.json", &art, 768 * 1024, 4096));
    CHECK_EQ(art.nsec, 1);
    const char *s;
    size_t n;
    CHECK(wa_section_text(&art, 1, &s, &n));
    wp_ctx c = {.mode = URLX_PROXY, .lang = "en"};
    wp_buf b;
    wp_buf_init(&b, page, sizeof(page));
    wa_section_page(&art, 1, s, n, &c, true, &mem, &b);
    CHECK(strstr(page, "Releases") != NULL);
    CHECK(strstr(page, "<table") != NULL || strstr(page, "<p>") != NULL);
    CHECK(strstr(page, "{|") == NULL && strstr(page, "|}") == NULL && strstr(page, "||") == NULL);
    CHECK(strstr(page, "http://en.wikipedia.org/wiki/") != NULL);
    free_article(&art);
}

static void test_article_math(void)
{
    CHECK(read_article("article-math.json", &art, 768 * 1024, 100));
    CHECK_EQ(art.nsec, 3);
    const char *s;
    size_t n;
    wp_ctx c = {.mode = URLX_GO, .lang = "en"};
    wp_buf b;
    for (int k = 1; k <= 3; k++) {
        CHECK(wa_section_text(&art, k, &s, &n));
        wp_buf_init(&b, page, sizeof(page));
        wa_section_page(&art, k, s, n, &c, true, &mem, &b);
        CHECK(strstr(page, "<math") == NULL && strstr(page, "</math") == NULL);
        CHECK(strstr(page, "{{") == NULL);
    }
    free_article(&art);
}

static void test_article_missing(void)
{
    CHECK(read_article("article-missing.json", &art, 768 * 1024, 64));
    CHECK(!strcmp(art.error, "missingtitle"));
    CHECK(!art.title[0]);
    wp_ctx c = {.mode = URLX_GO, .lang = "en"};
    wp_buf b;
    wp_buf_init(&b, page, sizeof(page));
    wa_error_page("No such page", art.error, art.info, &c, &b);
    CHECK(strstr(page, "Wikipedia has no article with this title.") != NULL);
    CHECK(strstr(page, "index.php?search=No") != NULL && strstr(page, "fulltext=1") != NULL);
    free_article(&art);
}

static void test_article_query(void)
{
    size_t len;
    char *data = load("article-query.json", &len);
    static wa_query q;
    wa_query_init(&q, grow);
    CHECK(data && feed(&q.j, data, len, 33));
    free(data);
    CHECK(!strncmp(q.thumb, "https://thumb.wikimedia.org/", 28));
    CHECK(q.has_langs && q.nlangs == 20);
    CHECK(strstr(q.langs, "de\tGerman\tPalm Pilot\n") != NULL);
    wp_ctx c = {.mode = URLX_GO, .lang = "en"};
    wp_buf b;
    wp_buf_init(&b, page, sizeof(page));
    wa_langs_page("Palm (device line)", q.langs, q.langs_len, &c, &b);
    CHECK(strstr(page, "de.wikipedia.org/wiki/Palm_Pilot") != NULL);
    // Russian and Arabic titles don't fit Windows-1252.
    CHECK(strstr(page, "ru.wikipedia.org") == NULL);
    CHECK(strstr(page, "more in other scripts") != NULL);
    free(q.langs);
}

// Sections with no text: out of Previous and Next, and out of the
// contents unless a subsection has text.
static void test_empty_sections(void)
{
    static char text[] = "Lead.\n==A==\nText a.\n==Notes==\n{{notelist}}\n<!-- c -->\n==B==\n{{Main|X}}\n"
                         "===B1===\n{{reflist}}\n===B2===\nText.\n==C==\n{{Main|Y}}\n===C1===\n\n"
                         "==References==\n{{Reflist}}\n[[Category:Z]]\n==D==\n* {{Official website|a.ca}}\n";
    static const char *const heads[] = {"==A==", "==Notes==", "==B==", "===B1===", "===B2===", "==C==",
                                        "===C1===", "==References==", "==D=="};
    static const char *const lines[] = {"A", "Notes", "B", "B1", "B2", "C", "C1", "References", "D"};
    static wa_sec secs[9];
    wa_article a;
    memset(&a, 0, sizeof(a));
    strcpy(a.title, "T");
    a.text = text;
    a.len = strlen(text);
    a.sec = secs;
    a.nsec = 9;
    for (int i = 0; i < 9; i++) {
        memset(&secs[i], 0, sizeof(secs[i]));
        secs[i].off = (uint32_t)(strstr(text, heads[i]) - text);
        secs[i].index = (uint16_t)(i + 1);
        secs[i].level = secs[i].toclevel = heads[i][2] == '=' ? 2 : 1;
        snprintf(secs[i].line, sizeof(secs[i].line), "%s", lines[i]);
        snprintf(secs[i].number, sizeof(secs[i].number), "%d", i + 1);
    }
    wp_ctx c = {.mode = URLX_GO, .lang = "en"};
    wa_mark_empty(&a, &c, &mem);
    static const bool empty[] = {false, true, true, true, false, true, true, true, false};
    static const bool hidden[] = {false, true, false, true, false, true, true, true, false};
    for (int i = 0; i < 9; i++) {
        CHECK_EQ(secs[i].empty, empty[i]);
        CHECK_EQ(secs[i].hidden, hidden[i]);
    }
    wp_buf b;
    wp_buf_init(&b, page, sizeof(page));
    wa_first_page(&a, &c, NULL, true, &mem, &b);
    CHECK(strstr(page, "pollen_section=1\">A</a>") != NULL);
    CHECK(strstr(page, ">Notes<") == NULL);
    CHECK(strstr(page, "3 B<br>") != NULL);           // a heading for B2, no link
    CHECK(strstr(page, "pollen_section=5\">B2</a>") != NULL);
    CHECK(strstr(page, "B1") == NULL);
    CHECK(strstr(page, " C<br>") == NULL && strstr(page, "C1") == NULL);
    CHECK(strstr(page, "References") == NULL);
    CHECK(strstr(page, "pollen_section=9\">D</a>") != NULL);
    CHECK(strstr(page, "pollen_full=0\">Full version</a>") != NULL);
    // A's Next is B2; B2's Previous is A and its Next D.
    const char *t;
    size_t n;
    wp_buf_init(&b, page, sizeof(page));
    CHECK(wa_section_text(&a, 1, &t, &n));
    wa_section_page(&a, 1, t, n, &c, true, &mem, &b);
    CHECK(strstr(page, "pollen_section=5\">B2 &gt;&gt;</a>") != NULL);
    CHECK(strstr(page, "&lt;&lt;") == NULL);
    CHECK(strstr(page, "pollen_full=1\">Full version</a>") != NULL);
    wp_buf_init(&b, page, sizeof(page));
    CHECK(wa_section_text(&a, 5, &t, &n));
    wa_section_page(&a, 5, t, n, &c, true, &mem, &b);
    CHECK(strstr(page, "pollen_section=1\">&lt;&lt; A</a>") != NULL);
    CHECK(strstr(page, "pollen_section=9\">D &gt;&gt;</a>") != NULL);
    // An empty section opened anyway still has its links.
    wp_buf_init(&b, page, sizeof(page));
    CHECK(wa_section_text(&a, 2, &t, &n));
    wa_section_page(&a, 2, t, n, &c, true, &mem, &b);
    CHECK(strstr(page, "&lt;&lt; A</a>") != NULL && strstr(page, "B2 &gt;&gt;</a>") != NULL);
}

static void test_addresses(void)
{
    char out[URLX_MAX];
    CHECK(wa_section_url("en", "Palm (PDA)", 3, out, sizeof(out)) &&
          !strcmp(out, "https://en.wikipedia.org/wiki/Palm_(PDA)?pollen_section=3"));
    CHECK(wa_section_url("en", "Palm", 0, out, sizeof(out)) && !strcmp(out, "https://en.wikipedia.org/wiki/Palm"));
    CHECK(wa_langs_url("en", "Palm", out, sizeof(out)) &&
          !strcmp(out, "https://en.wikipedia.org/wiki/Palm?pollen_langs=1"));
    CHECK(wa_full_url("en", "Palm (PDA)", 2, out, sizeof(out)) &&
          !strcmp(out, "https://en.wikipedia.org/wiki/Palm_(PDA)?pollen_full=2"));
    wp_route r;
    wp_route_url("http://en.wikipedia.org/wiki/Palm?pollen_section=12", &r);
    CHECK(r.kind == WR_ARTICLE && r.section == 12 && !r.langs && !strcmp(r.text, "Palm"));
    CHECK(!r.full);
    wp_route_url("http://en.wikipedia.org/wiki/Palm?pollen_langs=1", &r);
    CHECK(r.kind == WR_ARTICLE && r.langs && r.section == 0);
    wp_route_url("http://en.wikipedia.org/wiki/Palm?pollen_full=0", &r);
    CHECK(r.kind == WR_ARTICLE && r.full && r.section == 0 && !r.langs);
    wp_route_url("http://en.wikipedia.org/wiki/Palm?pollen_full=17", &r);
    CHECK(r.kind == WR_ARTICLE && r.full && r.section == 17);
    wp_route_url("http://en.wikipedia.org/wiki/Palm?pollen_full=", &r);
    CHECK(r.kind == WR_NONE);
    wp_route_url("http://en.wikipedia.org/wiki/Palm?pollen_full=2&x=1", &r);
    CHECK(r.kind == WR_NONE);
    wp_route_url("http://en.wikipedia.org/wiki/Palm?pollen_section=x", &r);
    CHECK(r.kind == WR_NONE);
    wp_route_url("http://en.wikipedia.org/wiki/Palm?pollen_section=3&action=edit", &r);
    CHECK(r.kind == WR_NONE);
    CHECK(wa_wikimedia_host("en.wikipedia.org"));
    CHECK(wa_wikimedia_host("upload.wikimedia.org"));
    CHECK(wa_wikimedia_host("en.wiktionary.org"));
    CHECK(!wa_wikimedia_host("wikipedia.org.example.com"));
    CHECK(!wa_wikimedia_host("notwikipedia.org"));
    char t[32];
    wa_wait_text(45, t, sizeof(t));
    CHECK(!strcmp(t, "45 seconds"));
    wa_wait_text(1, t, sizeof(t));
    CHECK(!strcmp(t, "1 second"));
    wa_wait_text(600, t, sizeof(t));
    CHECK(!strcmp(t, "10 minutes"));
}

static void test_retry_after(void)
{
    int64_t now = 1797706800;   // Sat, 19 Dec 2026 19:00:00 GMT
    CHECK_EQ(httpx_retry_after("120", 3, now, 600), 120);
    CHECK_EQ(httpx_retry_after(" 5 \r", 4, now, 600), 5);
    CHECK_EQ(httpx_retry_after(NULL, 0, now, 600), 60);
    CHECK_EQ(httpx_retry_after("", 0, now, 600), 60);
    CHECK_EQ(httpx_retry_after("0", 1, now, 600), 1);
    CHECK_EQ(httpx_retry_after("99999999", 8, now, 600), 600);
    CHECK_EQ(httpx_retry_after("soon", 4, now, 600), 60);
    CHECK_EQ(httpx_retry_after("12x", 3, now, 600), 60);
    const char *imf = "Sat, 19 Dec 2026 19:00:30 GMT";
    CHECK_EQ(httpx_retry_after(imf, strlen(imf), now, 600), 30);
    const char *rfc850 = "Saturday, 19-Dec-26 19:02:00 GMT";
    CHECK_EQ(httpx_retry_after(rfc850, strlen(rfc850), now, 600), 120);
    const char *asc = "Sat Dec 19 19:01:00 2026";
    CHECK_EQ(httpx_retry_after(asc, strlen(asc), now, 600), 60);
    const char *past = "Sat, 19 Dec 2026 18:00:00 GMT";
    CHECK_EQ(httpx_retry_after(past, strlen(past), now, 600), 1);
    const char *far = "Sun, 20 Dec 2026 19:00:00 GMT";
    CHECK_EQ(httpx_retry_after(far, strlen(far), now, 600), 600);
    // No clock yet: a date can't be read.
    CHECK_EQ(httpx_retry_after(imf, strlen(imf), 1000, 600), 60);
}

void test_wikitext(void)
{
    test_inline();
    test_drops();
    test_templates();
    test_infobox();
    test_blocks();
    test_math();
    test_captions();
    test_text_templates();
    test_article_short();
    test_article_table();
    test_article_math();
    test_article_missing();
    test_article_query();
    test_empty_sections();
    test_addresses();
    test_retry_after();
}
