// SPDX-License-Identifier: GPL-3.0-or-later
// The web proxy's page splitting.
#include <stdlib.h>
#include <string.h>
#include "check.h"
#include "pagesplit.h"

static ps_iter it;
static ps_part part;

// Splits html with limit; checks every part fits and the parts join back
// into html. Returns the number of parts; ends[] gets where each ends.
static int split(const char *html, size_t limit, size_t *ends, int max)
{
    size_t len = strlen(html), at = 0;
    int n = 0;
    ps_init(&it, html, len, limit);
    while (ps_next(&it, &part)) {
        CHECK_EQ(part.start, at);
        CHECK(part.end > part.start);
        CHECK(part.pre_len + (part.end - part.start) + part.post_len <= limit);
        at = part.end;
        if (n < max) {
            ends[n] = part.end;
        }
        n++;
        if (n > 1000) {
            break;
        }
    }
    CHECK_EQ(at, len);
    return n;
}

static void test_whole(void)
{
    size_t ends[4];
    CHECK_EQ(split("<p>short</p>", 1000, ends, 4), 1);
    CHECK_EQ(part.pre_len, 0);
    CHECK_EQ(part.post_len, 0);
    ps_init(&it, "", 0, 1000);
    CHECK(!ps_next(&it, &part));
}

static void test_blocks(void)
{
    // 100 paragraphs of 20 bytes each.
    char html[4096] = "";
    for (int i = 0; i < 100; i++) {
        strcat(html, "<p>paragraph  xx</p>");
    }
    CHECK_EQ(strlen(html), 2000);
    size_t ends[16];
    int n = split(html, 1024, ends, 16);
    CHECK_EQ(n, 4);
    for (int i = 0; i < n && i < 16; i++) {
        CHECK_EQ(ends[i] % 20, 0);
    }
}

static void test_reopen(void)
{
    // A list split in the middle: closed and opened again.
    char html[8192] = "<ul>";
    for (int i = 0; i < 60; i++) {
        strcat(html, "<li>item number xx</li>");
    }
    strcat(html, "</ul>");
    size_t ends[8];
    ps_init(&it, html, strlen(html), 1024);
    CHECK(ps_next(&it, &part));
    CHECK(!strcmp(part.post, "</ul>"));
    CHECK_EQ(part.pre_len, 0);
    CHECK(ps_next(&it, &part));
    CHECK(!strcmp(part.pre, "<ul>"));
    CHECK(split(html, 1024, ends, 8) >= 2);

    // A form keeps its hidden fields when opened again, and the split
    // avoids the middle of a link.
    char form[8192] = "<form action=\"/go\"><input type=\"hidden\" name=\"_u\" value=\"http://x/\"><table>";
    for (int i = 0; i < 40; i++) {
        strcat(form, "<tr><td><a href=\"/a\">link <b>bold</b><br>text</a></td></tr>");
    }
    strcat(form, "</table></form>");
    ps_init(&it, form, strlen(form), 1024);
    CHECK(ps_next(&it, &part));
    CHECK(!strcmp(part.post, "</table></form>"));
    CHECK(!strncmp(form + part.end - 5, "</tr>", 5));
    CHECK(ps_next(&it, &part));
    CHECK(!strcmp(part.pre, "<form action=\"/go\"><input type=\"hidden\" name=\"_u\" value=\"http://x/\"><table>"));
    CHECK(split(form, 1024, ends, 8) >= 2);
}

static void test_prefer_clean(void)
{
    // A table near the start, then paragraphs: the split lands after a
    // paragraph outside the table.
    char html[8192] = "<table><tr><td>a</td></tr></table>";
    for (int i = 0; i < 100; i++) {
        strcat(html, "<p>paragraph  xx</p>");
    }
    ps_init(&it, html, strlen(html), 1024);
    CHECK(ps_next(&it, &part));
    CHECK_EQ(part.post_len, 0);
    CHECK(!strncmp(html + part.end - 4, "</p>", 4));
}

static void test_hard_cut(void)
{
    // One long run of text with entities: cut, never inside one.
    char *html = malloc(5000);
    strcpy(html, "<p>");
    for (int i = 0; i < 600; i++) {
        strcat(html, "ab&amp;");
    }
    strcat(html, "</p>");
    size_t ends[16];
    int n = split(html, 1024, ends, 16);
    CHECK(n >= 4);
    for (int i = 0; i < n - 1 && i < 16; i++) {
        CHECK(html[ends[i]] != 'm' && html[ends[i]] != 'p' && html[ends[i]] != ';' &&
              (html[ends[i]] != 'a' || html[ends[i] - 1] != '&'));
    }
    ps_init(&it, html, strlen(html), 1024);
    CHECK(ps_next(&it, &part));
    CHECK(!strcmp(part.post, "</p>"));
    CHECK(ps_next(&it, &part));
    CHECK(!strcmp(part.pre, "<p>"));
    free(html);
}

static void test_page(void)
{
    const char *html = "<p>one</p><p>two</p>";
    ps_init(&it, html, strlen(html), 1000);
    CHECK(ps_next(&it, &part));
    char out[512];
    size_t n = ps_page(out, sizeof(out), "A & B", html, &part, 1, 1, "/go?p=7", false, 0);
    CHECK_EQ(n, strlen(out));
    CHECK(!strcmp(out, "<html><head><title>A &amp; B</title></head><body><p>one</p><p>two</p></body></html>"));
    ps_page(out, sizeof(out), "", html, &part, 2, 3, "/go?p=7", true, 1024);
    CHECK(!strcmp(out, "<html><head><title>Page</title></head><body><p>one</p><p>two</p><hr><p>"
                       "<a href=\"/go?p=7&amp;n=1\">Previous</a> Part 2 of 3 <a href=\"/go?p=7&amp;n=3\">Next</a>"
                       " | <a href=\"/go\">Address</a></p></body></html>"));
    ps_page(out, sizeof(out), "T", html, &part, 3, 3, "http://192.168.250.1/go?p=7", false, 1024);
    CHECK(strstr(out, "<p>(Page cut short, it was over 1 MB.)</p><hr><p><a href=\"http://192.168.250.1/go?p=7&amp;n=2\">"
                      "Previous</a> Part 3 of 3</p>") != NULL);
    ps_page(out, sizeof(out), "T", html, &part, 1, 1, "x", false, 512);
    CHECK(strstr(out, "<p>(Page cut short, it was over 512 KB.)</p></body>") != NULL);
    ps_page(out, sizeof(out), "T", html, &part, 1, 2, "x", false, 512);
    CHECK(strstr(out, "cut short") == NULL);
    CHECK_EQ(ps_page(out, 40, "T", html, &part, 1, 1, "x", false, 0), 39);
}

void test_pagesplit(void)
{
    test_page();
    test_whole();
    test_blocks();
    test_reopen();
    test_prefer_clean();
    test_hard_cut();
}
