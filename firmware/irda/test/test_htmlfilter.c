// SPDX-License-Identifier: GPL-3.0-or-later
// The web proxy's HTML filter, on small hand-written pages.
#include <stdlib.h>
#include <string.h>
#include "check.h"
#include "htmlfilter.h"

typedef struct {
    char buf[16384];
    size_t len;
} sink;

static void out(void *user, const char *data, size_t n)
{
    sink *s = user;
    if (s->len + n < sizeof(s->buf)) {
        memcpy(s->buf + s->len, data, n);
        s->len += n;
        s->buf[s->len] = 0;
    }
}

static hf *f;
static sink s1, s2;

// Filters html whole and a byte at a time; both must agree.
static int pictures;    // picture width with pictures on, 0 for off
static const char *const *drop_class, *const *drop_id;

static const char *run(const char *html, urlx_mode mode, const char *url, cs_kind cs)
{
    hf_config c = {.mode = mode, .url = url, .charset = cs, .out = out, .user = &s1, .pictures = pictures > 0,
                   .pic_width = pictures, .drop_class = drop_class, .drop_id = drop_id};
    s1.len = 0;
    s1.buf[0] = 0;
    hf_init(f, &c);
    hf_feed(f, (const uint8_t *)html, strlen(html));
    hf_finish(f);
    c.user = &s2;
    s2.len = 0;
    s2.buf[0] = 0;
    hf_init(f, &c);
    for (const char *p = html; *p; p++) {
        hf_feed(f, (const uint8_t *)p, 1);
    }
    hf_finish(f);
    CHECK(!strcmp(s1.buf, s2.buf));
    return s1.buf;
}

static int same(const char *got, const char *want, int line)
{
    if (strcmp(got, want)) {
        fprintf(stderr, "line %d:\n got: %s\nwant: %s\n", line, got, want);
        return 0;
    }
    return 1;
}

#define PROXY(html, want) CHECK(same(run(html, URLX_PROXY, "https://ex.com/d/page.html", CS_AUTO), want, __LINE__))
#define GO(html, want) CHECK(same(run(html, URLX_GO, "https://ex.com/d/page.html", CS_AUTO), want, __LINE__))

static void test_drop(void)
{
    PROXY("<!DOCTYPE html><html><head><title> My  page </title><meta charset=utf-8>"
          "<style>p{color:red}</style><script>if (a<b) document.write('<p>x</p>')</script>"
          "<link rel=stylesheet href=a.css></head><body><p>Hello</p></body></html>",
          "<p>Hello</p>");
    CHECK(!strcmp(hf_title(f), "My page"));
    PROXY("a<!-- <p>no</p> -->b<!---->c<!-->d", "abcd");
    PROXY("<svg><title>icon</title><path d=x/></svg>x<iframe src=y><p>no</p></iframe>y", "xy");
    PROXY("<video><p>no</p></video><audio></audio><canvas>c</canvas><template><p>t</p></template>z", "z");
    PROXY("<noscript><p>Turn on JS</p></noscript>", "<p>Turn on JS</p>");
    PROXY("<div hidden><p>no</p><div>nested</div></div><p style=\"color:red; display : none\">no</p>ok", "ok");
    PROXY("<script src=x.js />after", "after");
    PROXY("<form><textarea><p>&lt;b&gt;</textarea>", "<form action=\"http://ex.com/d/page.html\"><textarea>&lt;p&gt;&lt;b&gt;</textarea></form>");
}

static void test_text(void)
{
    PROXY("  a \n\t b  <b> c </b>d", "a b <b>c</b> d");
    PROXY("&amp;&lt;&gt;&quot;&#65;&#x42;&eacute;&copy 2026&nope;&", "&amp;&lt;&gt;\"AB\xe9\xa9 2026&amp;nope;&amp;");
    PROXY("caf\xc3\xa9 \xe2\x80\x9cq\xe2\x80\x9d \xe2\x80\x94 \xf0\x9f\x98\x80", "caf\xe9 \x93q\x94 \x97 ?");
    CHECK(same(run("caf\xe9 \x93q\x94", URLX_PROXY, "http://x/", CS_1252), "caf\xe9 \x93q\x94", __LINE__));
    CHECK(same(run("<meta charset=\"iso-8859-1\">\xc3\xa9", URLX_PROXY, "http://x/", CS_AUTO), "\xc3\xa9", __LINE__));
    // A charset from the header wins over the page's.
    CHECK(same(run("<meta charset=\"iso-8859-1\">\xc3\xa9", URLX_PROXY, "http://x/", CS_UTF8), "\xe9", __LINE__));
    PROXY("<pre>a  b\n  c</pre>", "<pre>a  b\n  c</pre>");
    PROXY("1 < 2 > 0", "1 &lt; 2 &gt; 0");
}

static void test_blocks(void)
{
    PROXY("<div>one</div><div>two<div>three</div></div>four", "one<br>two<br>three<br>four");
    PROXY("<p>a<p>b</p></p>c", "<p>a</p><p>b</p>c");
    PROXY("<p></p><p> </p><b></b><ul><li></li></ul><a href=x></a>x", "x");
    PROXY("<ul><li>a<li>b<ul><li>c</ul></ul>", "<ul><li>a</li><li>b<ul><li>c</li></ul></li></ul>");
    PROXY("<h2 id=Sec>Title</h2>", "<a name=\"Sec\"></a><h2>Title</h2>");
    PROXY("a<br><br><br><br>b", "a<br><br>b");
    PROXY("<blockquote><p>q</blockquote>", "<blockquote><p>q</p></blockquote>");
    PROXY("<b>bold <i>both</b> i</i>", "<b>bold <i>both</i></b> i");
    PROXY("<span>x</span><font>y</font>", "xy");
    PROXY("<p>a<div>b</div>c</p>", "<p>a<br>b<br>c</p>");
}

static void test_tables(void)
{
    PROXY("<table><tr><td>a</td><td>b</td></tr><tr><th>c</table>",
          "<table><tr><td>a</td><td>b</td></tr><tr><th>c</th></tr></table>");
    PROXY("<table><td>a</table>", "<table><tr><td>a</td></tr></table>");
    PROXY("<table><tr><td>a<table><tr><td>b</td><td>c</td></tr></table>d</td></tr></table>",
          "<table><tr><td>a<br>b<br>c<br>d</td></tr></table>");
    PROXY("<td>loose</td>cell", "loose<br>cell");
}

static void test_links(void)
{
    PROXY("<a href=\"/x?a=1&amp;b=2\" class=c onclick=\"f()\">X</a>", "<a href=\"http://ex.com/x?a=1&amp;b=2\">X</a>");
    PROXY("<a href=../up>U</a> <a href=#top>T</a> <a href=mailto:a@b.c>M</a>",
          "<a href=\"http://ex.com/up\">U</a> <a href=\"#top\">T</a> <a href=\"mailto:a@b.c\">M</a>");
    PROXY("<a href=\"javascript:go()\">J</a><a href=# id=x>H</a>", "J<a name=\"x\"></a>H");
    PROXY("<a href=a id=x>1</a><a href=b>2</a>, <a href=c>3</a><img src=i alt=I>",
          "<a href=\"http://ex.com/d/a\">1</a> <a href=\"http://ex.com/d/b\">2</a>, <a href=\"http://ex.com/d/c\">3</a>"
          " <a href=\"http://ex.com/d/i\">[I]</a>");
    PROXY("<a name=n></a><a id=i>I</a>", "<a name=\"n\"></a><a name=\"i\"></a>I");
    PROXY("<base href=\"https://cdn.ex.com/b/\"><a href=x>X</a>", "<a href=\"http://cdn.ex.com/b/x\">X</a>");
    PROXY("<a href=a>1<a href=b>2</a>", "<a href=\"http://ex.com/d/a\">1</a> <a href=\"http://ex.com/d/b\">2</a>");
    PROXY("<a href=\"/caf&eacute;?q=&copy=1\">c</a>", "<a href=\"http://ex.com/caf%C3%A9?q=&amp;copy=1\">c</a>");
    GO("<a href=\"/s?q=a b&amp;n=2#r\">S</a>", "<a href=\"/go?u=https://ex.com/s?q=a%2520b%26n=2#r\">S</a>");
    PROXY("<meta http-equiv=refresh content=\"0; url='/next'\">",
          "<p><a href=\"http://ex.com/next\">Continue</a></p>");
}

static void test_images(void)
{
    PROXY("<img src=p.jpg alt=\"A cat\">", "<a href=\"http://ex.com/d/p.jpg\">[A cat]</a>");
    PROXY("<img src=p.jpg alt=\"\">x<img src=t.gif width=1 height=1 alt=t>", "x");
    PROXY("<img src=p.jpg>", "<a href=\"http://ex.com/d/p.jpg\">[image]</a>");
    PROXY("<a href=/h><img src=logo.png alt=Home></a>", "<a href=\"http://ex.com/h\">[Home]</a>");
    PROXY("<img src=\"data:image/gif;base64,R0\" data-src=/real.jpg alt=R>", "<a href=\"http://ex.com/real.jpg\">[R]</a>");
    GO("<img src=//img.ex.com/p.png alt=\"a<b\">", "<a href=\"/go?u=https://img.ex.com/p.png\">[a&lt;b]</a>");

    // Pictures on: an img back through Pollen, sized only when the page
    // gives both sides in pixels.
    pictures = 160;
    PROXY("<img src=p.jpg alt=\"A cat\" width=640 height=480>",
          "<img src=\"http://ex.com/d/p.jpg\" alt=\"A cat\" width=\"160\" height=\"120\">");
    PROXY("<img src=p.jpg alt=\"\" width=\"100px\" height=\"50\">",
          "<img src=\"http://ex.com/d/p.jpg\" width=\"100\" height=\"50\">");
    PROXY("<img src=p.jpg width=100%>", "<img src=\"http://ex.com/d/p.jpg\" alt=\"image\">");
    PROXY("<img src=p.jpg width=300>x", "<img src=\"http://ex.com/d/p.jpg\" alt=\"image\">x");
    PROXY("<a href=/h><img src=logo.gif alt=Home></a>",
          "<a href=\"http://ex.com/h\"><img src=\"http://ex.com/d/logo.gif\" alt=\"Home\"></a>");
    PROXY("<img src=t.gif width=1 height=1 alt=t>ok", "ok");
    GO("<img src=//img.ex.com/p.png?s=2&t=3 alt=\"a<b\">",
       "<img src=\"/go?u=https://img.ex.com/p.png?s=2%26t=3\" alt=\"a&lt;b\">");
    // Kinds Pollen can't convert give their alt text, or nothing.
    PROXY("<img src=p.webp alt=Cat> <img src=\"i.SVG?x=1\" alt=\"\"><img src=a.avif>",
          "[Cat] [image]");
    PROXY("<img alt=Lost>", "[Lost]");
    GO("<img src=/w/logo.svg alt=Logo width=140 height=22>", "[Logo]");
    pictures = 320;
    PROXY("<img src=p.jpg alt=W width=1000 height=500> <img src=q.png alt=S width=200 height=50>",
          "<img src=\"http://ex.com/d/p.jpg\" alt=\"W\" width=\"320\" height=\"160\"> "
          "<img src=\"http://ex.com/d/q.png\" alt=\"S\" width=\"200\" height=\"50\">");
    pictures = 0;
}

static void test_forms(void)
{
    PROXY("<form action=/s method=GET><input type=search name=q value=\"x&quot;y\" placeholder=Find>"
          "<button>Search</button></form>",
          "<form action=\"http://ex.com/s\"><input type=\"text\" name=\"q\" value=\"x&quot;y\">"
          "<input type=\"submit\" value=\"Search\"></form>");
    GO("<form action=\"/s?x=1\"><input name=q></form>",
       "<form action=\"/go\"><input type=\"hidden\" name=\"_u\" value=\"https://ex.com/s\">"
       "<input type=\"hidden\" name=\"_e\" value=\"u\"><input type=\"text\" name=\"q\"></form>");
    GO("<form method=post action=login><input type=password name=p><input type=submit value=Go></form>",
       "<form action=\"/go?e=u&amp;u=https://ex.com/d/login\" method=\"post\"><input type=\"password\" name=\"p\">"
       "<input type=\"submit\" value=\"Go\"></form>");
    PROXY("<form><select name=s><option value=1 selected>One<option>Two</select>"
          "<input type=checkbox name=c checked><input type=hidden name=h value=v>"
          "<input type=button value=JS><button type=button>Menu</button><textarea name=t>Hi</textarea></form>",
          "<form action=\"http://ex.com/d/page.html\"><select name=\"s\"><option value=\"1\" selected>One</option>"
          "<option>Two</option></select><input type=\"checkbox\" name=\"c\" checked>"
          "<input type=\"hidden\" name=\"h\" value=\"v\"><textarea name=\"t\">Hi</textarea></form>");
    PROXY("<form action=a><form action=b><input name=x></form></form>",
          "<form action=\"http://ex.com/d/a\"><input type=\"text\" name=\"x\"></form>");
    PROXY("<form action=a><button name=go value=1>Go now</button></form>",
          "<form action=\"http://ex.com/d/a\"><input type=\"submit\" name=\"go\" value=\"1\"></form>");
    PROXY("<button onclick=x()>Menu</button>ok", "ok");
    PROXY("<input type=checkbox><label>Menu</label><select><option>x</select><textarea>t</textarea>.", "Menu.");
    PROXY("<form action=a><button> Go <b>on</b> </button></form>",
          "<form action=\"http://ex.com/d/a\"><input type=\"submit\" value=\"Go on\"></form>");
}

static void test_tokenizer(void)
{
    PROXY("<p title='a>b' class=\"c>d\">x</p>", "<p>x</p>");
    PROXY("<a href=x title=a\"b>y</a>", "<a href=\"http://ex.com/d/x\">y</a>");
    PROXY("a</ x>b</>c<?xml x?>d< e", "abcd&lt; e");
    PROXY("<P><A HREF=\"X\">Y</A></P>", "<p><a href=\"http://ex.com/d/X\">Y</a></p>");
    PROXY("<script>a='</scr'+'ipt>';</script >x", "x");
    PROXY("<title>a &amp; b</title><title>c</title>t", "t");
    CHECK(!strcmp(hf_title(f), "a & b"));
    // A tag longer than the buffer loses its cut attribute but keeps the rest.
    size_t big = HF_TAG_MAX + 100;
    char *html = malloc(big + 64);
    strcpy(html, "<a href=/ok title=\"");
    size_t n = strlen(html);
    memset(html + n, 'x', big);
    strcpy(html + n + big, "\">L</a>");
    PROXY(html, "<a href=\"http://ex.com/ok\">L</a>");
    free(html);
}

// Elements dropped by class or id, as for Wikipedia's Full version.
static void test_drop_list(void)
{
    static const char *const classes[] = {"navbox", "reference", "mw-editsection", NULL};
    static const char *const ids[] = {"toc", NULL};
    PROXY("<div class=\"navbox\"><p>nav</p></div><p>a</p>", "<p>nav</p><p>a</p>");
    drop_class = classes;
    drop_id = ids;
    PROXY("<div class=\"navbox\"><p>nav</p></div><p>a</p>", "<p>a</p>");
    // One class among several, any spacing; a word only, not part of one.
    PROXY("<div class=\"x  navbox\tnowrap\"><p>nav</p></div>b", "b");
    PROXY("<p>a<sup class=reference id=cite_ref-1>[1]</sup> b</p>", "<p>a b</p>");
    PROXY("<div class=\"navbox-styles\">kept</div><div class=\"Navbox\">kept too</div>", "kept<br>kept too");
    // Nesting: the same element inside closes with it, the drop doesn't end early.
    PROXY("<div class=navbox><div><div>x</div>y</div>z</div><p>after</p>", "<p>after</p>");
    PROXY("<h2>T<span class=\"mw-editsection\"><span>[</span>edit<span>]</span></span></h2>",
          "<h2>T</h2>");
    PROXY("<div id=toc><ul><li>a</li></ul></div><p>b</p><div id=\"toc2\">c</div>", "<p>b</p>c");
    // A void element with the class goes too.
    PROXY("a<img class=\"reference\" src=x.png alt=pic>b", "ab");
    drop_class = drop_id = NULL;
}

void test_htmlfilter(void)
{
    f = malloc(sizeof(*f));
    test_drop();
    test_text();
    test_blocks();
    test_tables();
    test_links();
    test_images();
    test_forms();
    test_tokenizer();
    test_drop_list();
    free(f);
}
