// SPDX-License-Identifier: GPL-3.0-or-later
// Wikipedia mode: addresses, the API readers against saved real replies
// (fixtures/wiki, trimmed), and the pages made from them.
#include <stdlib.h>
#include <string.h>
#include "check.h"
#include "wikipage.h"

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

// Feeds a reply to a reader's jx in chunks of chunk bytes.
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

static int count(const char *s, const char *what)
{
    int n = 0;
    size_t k = strlen(what);
    for (const char *p = strstr(s, what); p; p = strstr(p + k, what)) {
        n++;
    }
    return n;
}

// Every tag the builders use opened as often as closed.
static bool balanced(const char *s)
{
    static const char *pairs[][2] = {{"<a ", "</a>"}, {"<b>", "</b>"}, {"<i>", "</i>"}, {"<li>", "</li>"},
                                     {"<ul>", "</ul>"}, {"<ol>", "</ol>"}, {"<p>", "</p>"}, {"<form", "</form>"},
                                     {"<h3>", "</h3>"}};
    for (size_t i = 0; i < sizeof(pairs) / sizeof(pairs[0]); i++) {
        if (count(s, pairs[i][0]) != count(s, pairs[i][1])) {
            fprintf(stderr, "unbalanced %s: %d against %d\n", pairs[i][0], count(s, pairs[i][0]), count(s, pairs[i][1]));
            return false;
        }
    }
    return true;
}

static bool route(const char *url, wr_kind kind, const char *lang, const char *text)
{
    wp_route r;
    wp_route_url(url, &r);
    if (r.kind != kind || (lang && strcmp(r.lang, lang)) || (text && strcmp(r.text, text))) {
        fprintf(stderr, "route %s: kind %d lang %s text %s\n", url, r.kind, r.lang, r.text);
        return false;
    }
    return true;
}

static void test_namespaces(void)
{
    static const char *const other[] = {"Talk:Foo", "User:Bob", "User talk:Bob", "user_talk:Bob", "Wikipedia:About",
                                       "WP:NPOV", "Project:X", "File:A.png", "Image:A.png", "MediaWiki:Main", "Template:Infobox",
                                       "Help:Contents", "Category:Cats", "category:Cats", "Portal:Art", "Draft:New", "Module:Foo",
                                       "TimedText:A.srt", "Book:B", "Education Program:C", "Gadget:G", "Topic:T",
                                       "Wikipedia talk:Foo", "File_talk:A.png", "Category talk:Cats", "Template talk:T",
                                       "Special:Log", "Media:A.ogg", " Category :Cats"};
    for (size_t i = 0; i < sizeof(other) / sizeof(other[0]); i++) {
        if (wp_title_is_article(other[i], NULL)) {
            fprintf(stderr, "namespace missed: %s\n", other[i]);
            CHECK(false);
        }
    }
    static const char *const art[] = {"Avengers: Doomsday", "Foo", "Star Trek: Voyager", "Category", "Talk", "Talk about it: part 2",
                                     "Re:Zero", ":Foo", "Doctor Who: Series talk", "Fileserver:x", "Users:x"};
    for (size_t i = 0; i < sizeof(art) / sizeof(art[0]); i++) {
        if (!wp_title_is_article(art[i], NULL)) {
            fprintf(stderr, "article lost: %s\n", art[i]);
            CHECK(false);
        }
    }
    // Routing sends other namespaces to the normal path.
    CHECK(route("http://en.wikipedia.org/wiki/Category:Cats", WR_NONE, NULL, NULL));
    CHECK(route("http://en.wikipedia.org/wiki/Talk:Foo", WR_NONE, NULL, NULL));
    CHECK(route("http://en.wikipedia.org/wiki/File:A.png", WR_NONE, NULL, NULL));
    CHECK(route("http://en.wikipedia.org/wiki/Avengers:_Doomsday", WR_ARTICLE, "en", "Avengers: Doomsday"));

    // The namespaces from a siteinfo reply: names, canonical names and aliases, not the main one.
    static const char info[] =
        "{\"query\":{\"general\":{\"mainpage\":\"Wikipedia:Hauptseite\"},\"namespaces\":{"
        "\"0\":{\"id\":0,\"case\":\"first-letter\",\"name\":\"\",\"subpages\":false,\"content\":true},"
        "\"-1\":{\"id\":-1,\"case\":\"first-letter\",\"name\":\"Spezial\",\"canonical\":\"Special\"},"
        "\"14\":{\"id\":14,\"case\":\"first-letter\",\"name\":\"Kategorie\",\"subpages\":false,\"canonical\":\"Category\"},"
        "\"15\":{\"id\":15,\"name\":\"Kategorie Diskussion\",\"canonical\":\"Category talk\"}},"
        "\"namespacealiases\":[{\"id\":6,\"alias\":\"Bild\"},{\"id\":1,\"alias\":\"WD\"}]}}";
    static wp_query q;
    wp_query_init(&q);
    CHECK(feed(&q.j, info, strlen(info), 5));
    CHECK(!strcmp(q.mainpage, "Wikipedia:Hauptseite"));
    CHECK(!wp_title_is_article("Kategorie:Katzen", &q.ns));
    CHECK(!wp_title_is_article("kategorie_diskussion:Katzen", &q.ns));
    CHECK(!wp_title_is_article("Spezial:Zufall", &q.ns));
    CHECK(!wp_title_is_article("Bild:A.png", &q.ns));
    CHECK(!wp_title_is_article("Category:Cats", &q.ns));
    CHECK(wp_title_is_article("Kategorie:Katzen", NULL));
    CHECK(wp_title_is_article("Star Trek: Voyager", &q.ns));
    CHECK(wp_title_is_article("Hauptseite", &q.ns));
}

static void test_route(void)
{
    CHECK(route("http://en.wikipedia.org/", WR_FEED, "en", ""));
    CHECK(route("https://en.wikipedia.org", WR_FEED, "en", ""));
    CHECK(route("http://de.m.wikipedia.org/wiki/", WR_FEED, "de", ""));
    CHECK(route("https://EN.Wikipedia.ORG/wiki", WR_FEED, "en", ""));
    CHECK(route("http://en.wikipedia.org/wiki/Main_Page", WR_ARTICLE, "en", "Main Page"));
    CHECK(route("http://fr.wikipedia.org/wiki/Caf%C3%A9_au_lait", WR_ARTICLE, "fr", "Caf\xc3\xa9 au lait"));
    // Typed on the PDA in Windows-1252.
    CHECK(route("http://fr.wikipedia.org/wiki/Caf%E9", WR_ARTICLE, "fr", "Caf\xc3\xa9"));
    CHECK(route("http://en.wikipedia.org/wiki/C%2B%2B", WR_ARTICLE, "en", "C++"));
    CHECK(route("http://en.wikipedia.org/wiki/A+B", WR_ARTICLE, "en", "A+B"));
    CHECK(route("http://en.wikipedia.org/wiki/AC/DC", WR_ARTICLE, "en", "AC/DC"));
    CHECK(route("http://en.wikipedia.org/wiki/Foo#History", WR_ARTICLE, "en", "Foo"));
    CHECK(route("http://en.wikipedia.org/wiki/Foo?action=edit", WR_NONE, NULL, NULL));
    CHECK(route("http://en.wikipedia.org/wiki/Special:RecentChanges", WR_NONE, NULL, NULL));
    CHECK(route("http://en.wikipedia.org/wiki/Special:Random", WR_RANDOM, "en", NULL));
    CHECK(route("http://en.wikipedia.org/wiki/special:random", WR_RANDOM, "en", NULL));
    CHECK(route("http://en.wikipedia.org/w/index.php?title=Special:Random", WR_RANDOM, "en", NULL));
    CHECK(route("http://en.wikipedia.org/wiki/Special:Search?search=palm+pilot", WR_SEARCH, "en", "palm pilot"));
    CHECK(route("http://en.wikipedia.org/wiki/Special:Search?search=caf%E9&go=Go", WR_SEARCH, "en", "caf\xc3\xa9"));
    CHECK(route("http://en.wikipedia.org/wiki/Special:Search?search=caf%C3%A9", WR_SEARCH, "en", "caf\xc3\xa9"));
    CHECK(route("http://en.wikipedia.org/wiki/Special:Search?search=%20a%20", WR_SEARCH, "en", "a"));
    CHECK(route("http://en.wikipedia.org/wiki/Special:Search", WR_SEARCH, "en", ""));
    CHECK(route("http://en.wikipedia.org/w/index.php?title=Special%3ASearch&search=x&fulltext=1", WR_SEARCH, "en", "x"));
    wp_route r;
    wp_route_url("http://en.wikipedia.org/w/index.php?search=x&fulltext=Search", &r);
    CHECK(r.fulltext);
    wp_route_url("http://en.wikipedia.org/wiki/Special:Search?search=x", &r);
    CHECK(!r.fulltext);
    CHECK(route("http://en.wikipedia.org/w/index.php?title=Foo&action=history", WR_NONE, NULL, NULL));
    CHECK(route("http://en.wikipedia.org/w/api.php?action=query", WR_NONE, NULL, NULL));
    CHECK(route("http://en.wikipedia.org/static/x.png", WR_NONE, NULL, NULL));
    CHECK(route("http://www.wikipedia.org/", WR_PORTAL, "", NULL));
    CHECK(route("https://wikipedia.org", WR_PORTAL, "", NULL));
    wp_route_url("http://www.wikipedia.org/?lang=de", &r);
    CHECK(r.kind == WR_PORTAL && !strcmp(r.set_lang, "de"));
    wp_route_url("http://www.wikipedia.org/?lang=../x", &r);
    CHECK(r.kind == WR_PORTAL && !r.set_lang[0]);
    wp_route_url("http://www.wikipedia.org/history", &r);
    CHECK(r.kind == WR_HISTORY && !r.clear);
    wp_route_url("http://www.wikipedia.org/history?clear=1", &r);
    CHECK(r.kind == WR_HISTORY && r.clear);
    CHECK(route("https://www.wikipedia.org/search-redirect.php?family=wikipedia&language=de&search=Palme&go=Go",
                WR_SEARCH, "de", "Palme"));
    CHECK(route("http://www.wikipedia.org/wiki/Foo", WR_NONE, NULL, NULL));
    CHECK(route("http://www.wikipedia.org/portal/x.css", WR_NONE, NULL, NULL));
    CHECK(route("http://example.com/wiki/Foo", WR_NONE, NULL, NULL));
    CHECK(route("http://wikipedia.org.example.com/", WR_NONE, NULL, NULL));
    CHECK(route("http://en.wikipedia.org:8080/", WR_NONE, NULL, NULL));
    CHECK(route("http://m.wikipedia.org/", WR_NONE, NULL, NULL));
    CHECK(route("http://x.wikipedia.org/", WR_NONE, NULL, NULL));
    CHECK(route("http://e_n.wikipedia.org/", WR_NONE, NULL, NULL));
    CHECK(route("ftp://en.wikipedia.org/", WR_NONE, NULL, NULL));
    CHECK(route("http://zh-yue.wikipedia.org/wiki/X", WR_ARTICLE, "zh-yue", "X"));
}

static void test_urls(void)
{
    char out[URLX_MAX];
    CHECK(wp_article_url("en", "AT&T", 4, out, sizeof(out)) && !strcmp(out, "https://en.wikipedia.org/wiki/AT%26T"));
    CHECK(wp_article_url("en", "C++ (language)", 14, out, sizeof(out)) &&
          !strcmp(out, "https://en.wikipedia.org/wiki/C%2B%2B_(language)"));
    CHECK(wp_article_url("fr", "Caf\xc3\xa9 au lait", 13, out, sizeof(out)) &&
          !strcmp(out, "https://fr.wikipedia.org/wiki/Caf%C3%A9_au_lait"));
    CHECK(wp_article_url("en", "What?#\"%", 8, out, sizeof(out)) &&
          !strcmp(out, "https://en.wikipedia.org/wiki/What%3F%23%22%25"));
    CHECK(wp_article_url("en", "Star Wars: A New Hope", 21, out, sizeof(out)) &&
          !strcmp(out, "https://en.wikipedia.org/wiki/Star_Wars:_A_New_Hope"));
    CHECK(!wp_article_url("en", "Long title", 10, out, 34));
    // Round trip through the router.
    wp_route r;
    CHECK(wp_article_url("de", "Stra\xc3\x9f" "e 1/2 & C++", 17, out, sizeof(out)));
    wp_route_url(out, &r);
    CHECK(r.kind == WR_ARTICLE && !strcmp(r.text, "Stra\xc3\x9f" "e 1/2 & C++"));
    CHECK(wp_same_title("Main_Page", "Main Page"));
    CHECK(!wp_same_title("Main_Page", "Main Pages"));
    CHECK(wp_lang_valid("en", 2) && wp_lang_valid("simple", 6) && !wp_lang_valid("www", 3) && !wp_lang_valid("e", 1));
    CHECK(wp_lang_listed("no") && !wp_lang_listed("ja"));
}

static char page[65536];

static size_t feed_page(const char *name, size_t chunk, urlx_mode mode, size_t room, wp_feed *f, bool *ok)
{
    size_t len;
    char *data = load(name, &len);
    wp_feed_init(f);
    *ok = data && feed(&f->j, data, len, chunk);
    free(data);
    wp_buf b;
    wp_buf_init(&b, page, room);
    wp_ctx c = {.mode = mode, .lang = name[5] == 'd' ? "de" : "en"};
    wp_feed_page(f, &c, "19 December 2026", &b);
    return b.len;
}

static void test_feed(void)
{
    static wp_feed f;
    static char first[65536];
    bool ok;
    size_t n = feed_page("feed-en.json", 4096, URLX_GO, sizeof(page), &f, &ok);
    CHECK(ok);
    CHECK(!wp_feed_empty(&f));
    CHECK(!strcmp(f.tfa.title, "Martinique_macaw") && !strcmp(f.tfa.norm, "Martinique macaw"));
    CHECK(f.nread == WP_READ_MAX);
    CHECK(f.nnews == 4);
    CHECK(f.nday == WP_DAY_MAX);
    CHECK(f.day[0].has_year && f.day[0].year == 2016 && f.day[0].npages == 2);
    memcpy(first, page, n + 1);
    // The same page whatever the chunks.
    static const size_t chunks[] = {1, 7, 333};
    for (size_t i = 0; i < sizeof(chunks) / sizeof(chunks[0]); i++) {
        size_t n2 = feed_page("feed-en.json", chunks[i], URLX_GO, sizeof(page), &f, &ok);
        CHECK(ok && n2 == n && !memcmp(page, first, n));
    }
    CHECK(balanced(first));
    CHECK(strstr(first, "<a href=\"/go?u=https://en.wikipedia.org/wiki/Martinique_macaw\">Martinique macaw</a>"));
    // Two sentences of the extract.
    CHECK(strstr(first, "by Jacques Bouton.</p>"));
    CHECK(!strstr(first, "No other evidence"));
    CHECK(count(first, "<li>") == WP_READ_MAX + 4 + WP_DAY_MAX);
    CHECK(strstr(first, ">Killing of JonBen\xe9t Ramsey</a>"));
    CHECK(strstr(first, "/wiki/Killing_of_JonBen%25C3%25A9t_Ramsey\""));
    // News stories keep their links, lose comments and attributes.
    CHECK(strstr(first, "<a href=\"/go?u=https://en.wikipedia.org/wiki/Raoni_Metuktire\">Raoni Metuktire</a>"));
    CHECK(!strstr(first, "<!--") && !strstr(first, "mw:") && !strstr(first, "id="));
    CHECK(strstr(first, "<b>2016</b> Andrei Karlov"));
    CHECK(strstr(first, "<input type=\"hidden\" name=\"_u\" value=\"https://en.wikipedia.org/wiki/Special:Search\">"));
    CHECK(strstr(first, "<a href=\"/go?u=https://en.wikipedia.org/wiki/Special:Random\">Random</a>"));
    CHECK(strstr(first, "<a href=\"/go?u=https://www.wikipedia.org/history\">History</a>"));
    for (size_t i = 0; i < n; i++) {
        if ((unsigned char)first[i] == 0xc3) {
            CHECK(!"UTF-8 left in the page");
            break;
        }
    }

    // Proxy mode.
    n = feed_page("feed-en.json", 4096, URLX_PROXY, sizeof(page), &f, &ok);
    CHECK(strstr(page, "<a href=\"http://en.wikipedia.org/wiki/Martinique_macaw\">"));
    CHECK(strstr(page, "<form action=\"http://en.wikipedia.org/wiki/Special:Search\">"));
    CHECK(!strstr(page, "/go?"));
    CHECK(balanced(page));

    // German, with soft hyphens and a link with a section.
    n = feed_page("feed-de.json", 100, URLX_GO, sizeof(page), &f, &ok);
    CHECK(ok && !wp_feed_empty(&f));
    CHECK(balanced(page));
    CHECK(strstr(page, ">Kongresses der Vereinigten Staaten</a>"));
    CHECK(strstr(page, "de.wikipedia.org/wiki/Kongress_der_Vereinigten_Staaten\""));
    CHECK(strstr(page, "de.wikipedia.org/wiki/Epstein-Akten\""));
    CHECK(strchr(page, '\xad') == NULL);
    CHECK(strstr(page, "\xfc"));    // u umlaut in Windows-1252

    // A page cut short stays well formed.
    for (size_t room = 200; room < 8000; room += 377) {
        n = feed_page("feed-en.json", 4096, URLX_GO, room, &f, &ok);
        CHECK(n < room);
        CHECK(balanced(page));
    }

    // No feed.
    n = feed_page("feed-404.json", 4096, URLX_GO, sizeof(page), &f, &ok);
    CHECK(ok && wp_feed_empty(&f));
    n = feed_page("feed-mostread-only.json", 64, URLX_GO, sizeof(page), &f, &ok);
    CHECK(ok && !wp_feed_empty(&f) && f.nread == 3);
    CHECK(strstr(page, "<h3>Trending</h3>") && !strstr(page, "Featured"));
    CHECK(balanced(page));
    // A reply that isn't JSON.
    wp_feed_init(&f);
    CHECK(!feed(&f.j, "<html>busy</html>", 17, 4));
}

static void test_search(void)
{
    static wp_search s;
    size_t len;
    char *data = load("search.json", &len);
    wp_search_init(&s);
    CHECK(data && feed(&s.j, data, len, 13));
    free(data);
    CHECK(s.n == 6 && !s.error[0]);
    wp_buf b;
    wp_buf_init(&b, page, sizeof(page));
    wp_ctx c = {.mode = URLX_GO, .lang = "en"};
    wp_search_page(&s, &c, "palm pilot", &b);
    CHECK(!strcmp(b.title, "Search: palm pilot"));
    CHECK(balanced(page));
    CHECK(count(page, "<p><a ") == 7);    // the results and the links under the search box
    // In rank order: PalmPilot (index 1) before Palm OS (5) and PDA (15).
    const char *a = strstr(page, ">PalmPilot</a>"), *o = strstr(page, ">Palm OS</a>"),
               *p = strstr(page, ">Personal digital assistant</a>");
    CHECK(a && o && p && a < o && o < p);
    CHECK(strstr(page, "<b>Palm</b><b>Pilot</b> Personal"));
    CHECK(!strstr(page, "span"));
    CHECK(strstr(page, "tasks within the OS.&quot; <b>Palm</b>"));
    CHECK(strstr(page, "value=\"palm pilot\""));

    wp_search_init(&s);
    static const char none[] = "{\"batchcomplete\":true}";
    CHECK(feed(&s.j, none, strlen(none), 5));
    wp_buf_init(&b, page, sizeof(page));
    wp_search_page(&s, &c, "zzq \xc3\xa9", &b);
    CHECK(strstr(page, "No results for <b>zzq \xe9</b>"));
    CHECK(balanced(page));

    wp_search_init(&s);
    static const char err[] = "{\"error\":{\"code\":\"badvalue\",\"info\":\"Bad <thing>\"},\"servedby\":\"x\"}";
    CHECK(feed(&s.j, err, strlen(err), 3));
    wp_buf_init(&b, page, sizeof(page));
    wp_search_page(&s, &c, "x", &b);
    CHECK(strstr(page, "Bad &lt;thing&gt;"));
}

static void test_query(void)
{
    static wp_query q;
    size_t len;
    char *data = load("exact.json", &len);
    wp_query_init(&q);
    CHECK(data && feed(&q.j, data, len, 3));
    free(data);
    CHECK(q.any && !q.missing && !strcmp(q.title, "PalmPilot"));

    data = load("exact-missing.json", &len);
    wp_query_init(&q);
    CHECK(data && feed(&q.j, data, len, 4096));
    free(data);
    CHECK(q.any && q.missing);

    data = load("random.json", &len);
    wp_query_init(&q);
    CHECK(data && feed(&q.j, data, len, 1));
    free(data);
    CHECK(q.any && !q.missing && !strcmp(q.title, "Bouazzaoui"));

    data = load("siteinfo-de.json", &len);
    wp_query_init(&q);
    CHECK(data && feed(&q.j, data, len, 10));
    free(data);
    CHECK(!q.any && !strcmp(q.mainpage, "Wikipedia:Hauptseite"));

    static const char inv[] = "{\"query\":{\"pages\":[{\"title\":\"A|B\",\"invalidreason\":\"x\",\"invalid\":true}]}}";
    wp_query_init(&q);
    CHECK(feed(&q.j, inv, strlen(inv), 7));
    CHECK(q.missing);
}

static void test_history(void)
{
    static wp_hist h, h2;
    memset(&h, 0, sizeof(h));
    CHECK(wp_hist_add(&h, "en", "Palm_OS"));
    CHECK(wp_hist_add(&h, "de", "Palme"));
    CHECK(!wp_hist_add(&h, "de", "Palme"));
    CHECK(wp_hist_add(&h, "en", "Palm OS"));
    CHECK(h.n == 2 && !strcmp(h.it[0].title, "Palm OS") && !strcmp(h.it[1].lang, "de"));
    CHECK(wp_hist_add(&h, "fr", "Palme"));
    CHECK(h.n == 3);
    CHECK(!wp_hist_add(&h, "en", "") && !wp_hist_add(&h, "en", "a\nb"));
    for (int i = 0; i < 60; i++) {
        char t[32];
        snprintf(t, sizeof(t), "Title %d", i);
        wp_hist_add(&h, "en", t);
    }
    CHECK(h.n == WP_HIST_MAX && !strcmp(h.it[0].title, "Title 59") && !strcmp(h.it[49].title, "Title 10"));
    static char saved[WP_HIST_SAVE_MAX];
    size_t n = wp_hist_save(&h, saved, sizeof(saved));
    wp_hist_load(&h2, saved, n);
    CHECK(h2.n == WP_HIST_MAX && !memcmp(&h2.it, &h.it, sizeof(h.it)));
    // Past the size the oldest go.
    n = wp_hist_save(&h, saved, 100);
    CHECK(n <= 100);
    wp_hist_load(&h2, saved, n);
    CHECK(h2.n == 8 && !strcmp(h2.it[0].title, "Title 59"));
    // Bad lines are skipped.
    static const char junk[] = "en\tGood\nxx\n\tNo lang\nEN\tBad lang\nde\t\nfr\tFine\xc3\xa9\nfr\tBad\xe9\nen\tLast";
    wp_hist_load(&h2, junk, strlen(junk));
    CHECK(h2.n == 3 && !strcmp(h2.it[1].title, "Fine\xc3\xa9") && !strcmp(h2.it[2].title, "Last"));

    memset(&h, 0, sizeof(h));
    wp_hist_add(&h, "en", "PalmPilot");
    wp_hist_add(&h, "de", "M\xc3\xbcnchen");
    wp_buf b;
    wp_buf_init(&b, page, sizeof(page));
    wp_ctx c = {.mode = URLX_PROXY, .lang = "en"};
    wp_hist_page(&h, &c, &b);
    CHECK(balanced(page));
    CHECK(strstr(page, "<li><a href=\"http://de.wikipedia.org/wiki/M%C3%BCnchen\">M\xfcnchen</a> (de)</li>"));
    CHECK(strstr(page, "<li><a href=\"http://en.wikipedia.org/wiki/PalmPilot\">PalmPilot</a></li>"));
    CHECK(strstr(page, "<a href=\"http://www.wikipedia.org/history?clear=1\">Clear history</a>"));
    memset(&h, 0, sizeof(h));
    wp_buf_init(&b, page, sizeof(page));
    wp_hist_page(&h, &c, &b);
    CHECK(strstr(page, "Nothing opened yet") && !strstr(page, "clear=1"));
}

static void test_portal(void)
{
    wp_buf b;
    wp_buf_init(&b, page, sizeof(page));
    wp_ctx c = {.mode = URLX_GO, .lang = "fr"};
    wp_portal_page(&c, "No feed today.", &b);
    CHECK(balanced(page));
    CHECK(!strcmp(b.title, "Wikipedia"));
    CHECK(strstr(page, "<b>Fran\xe7" "ais</b>"));
    CHECK(strstr(page, "<a href=\"/go?u=https://www.wikipedia.org/?lang=de\">Deutsch</a>"));
    CHECK(strstr(page, "<a href=\"/go?u=https://fr.wikipedia.org/\">Today</a>"));
    CHECK(strstr(page, "value=\"https://fr.wikipedia.org/wiki/Special:Search\""));
    CHECK(strstr(page, "<p>No feed today.</p>"));
    CHECK(!strstr(page, "Languages</a>"));
    static char whole[70000];
    size_t n = wp_wrap(whole, sizeof(whole), "A & B", page, b.len);
    CHECK(n == strlen(whole));
    static const char head[] = "<html><head><title>A &amp; B</title></head><body>";
    CHECK(!strncmp(whole, head, strlen(head)));
    CHECK(strstr(whole, "</body></html>"));
}

void test_wikipage(void)
{
    test_route();
    test_namespaces();
    test_urls();
    test_feed();
    test_search();
    test_query();
    test_history();
    test_portal();
}
