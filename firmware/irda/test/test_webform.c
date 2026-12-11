// SPDX-License-Identifier: GPL-3.0-or-later
// The web pages' pure parts: escaping, forms, names, auth and multipart.
#include <string.h>
#include "check.h"
#include "webform.h"

static void test_escape(void)
{
    char out[64];
    CHECK_EQ(web_escape("a<b>&\"c'", out, sizeof(out)), 27);
    CHECK(strcmp(out, "a&lt;b&gt;&amp;&quot;c&#39;") == 0);
    // Cut at a whole entity.
    CHECK_EQ(web_escape("ab&cd", out, 6), 2);
    CHECK(strcmp(out, "ab") == 0);
    // Cut at a whole UTF-8 character: e acute is 2 bytes.
    CHECK_EQ(web_escape("ab\xc3\xa9", out, 4), 2);
    CHECK(strcmp(out, "ab") == 0);
    CHECK_EQ(web_escape("ab\xc3\xa9", out, 5), 4);
    CHECK_EQ(web_escape("", out, sizeof(out)), 0);
    CHECK_EQ(out[0], 0);

    CHECK_EQ(web_url_encode("a b/c&d.txt", out, sizeof(out)), 17);
    CHECK(strcmp(out, "a%20b%2Fc%26d.txt") == 0);
    CHECK_EQ(web_url_encode("ab c", out, 5), 2);
    CHECK(strcmp(out, "ab") == 0);
}

static void test_decode(void)
{
    char out[32];
    CHECK(web_url_decode("a+b%2Fc%41", 10, out, sizeof(out)));
    CHECK(strcmp(out, "a b/cA") == 0);
    CHECK(!web_url_decode("a%2", 3, out, sizeof(out)));
    CHECK(!web_url_decode("a%zz", 4, out, sizeof(out)));
    CHECK(!web_url_decode("a%00b", 5, out, sizeof(out)));
    // Too long for out.
    CHECK(!web_url_decode("abcd", 4, out, 4));
    CHECK(web_url_decode("abc", 3, out, 4));
    CHECK(web_url_decode("", 0, out, sizeof(out)));
    CHECK_EQ(out[0], 0);

    const char *form = "s=My+Net&p=pa%26ss&empty=&flag&sx=no";
    CHECK(web_form_get(form, "s", out, sizeof(out)));
    CHECK(strcmp(out, "My Net") == 0);
    CHECK(web_form_get(form, "p", out, sizeof(out)));
    CHECK(strcmp(out, "pa&ss") == 0);
    CHECK(web_form_get(form, "empty", out, sizeof(out)));
    CHECK_EQ(out[0], 0);
    CHECK(web_form_get(form, "flag", out, sizeof(out)));
    CHECK(web_form_get(form, "sx", out, sizeof(out)));
    CHECK(strcmp(out, "no") == 0);
    CHECK(!web_form_get(form, "x", out, sizeof(out)));
    CHECK(!web_form_get(form, "S", out, sizeof(out)));
    CHECK(!web_form_get("p=abcdef", "p", out, 4));
}

static void test_names(void)
{
    CHECK(web_name_ok("memo.txt"));
    CHECK(web_name_ok("a b (2).pdb"));
    CHECK(!web_name_ok(""));
    CHECK(!web_name_ok("."));
    CHECK(!web_name_ok(".."));
    CHECK(!web_name_ok(".receiving.part"));
    CHECK(!web_name_ok("../phonebook.txt"));
    CHECK(!web_name_ok("a/b"));
    CHECK(!web_name_ok("a\\b"));
    CHECK(!web_name_ok("a\nb"));
    char longname[300];
    memset(longname, 'a', 256);
    longname[256] = 0;
    CHECK(!web_name_ok(longname));
    longname[255] = 0;
    CHECK(web_name_ok(longname));

    char out[128];
    CHECK(web_upload_name("C:\\Palm\\Memo.PDB", out, sizeof(out), 79));
    CHECK(strcmp(out, "Memo.PDB") == 0);
    CHECK(web_upload_name("../../x/a:b?.txt", out, sizeof(out), 79));
    CHECK(strcmp(out, "a_b_.txt") == 0);
    CHECK(web_upload_name("CON.txt", out, sizeof(out), 79));
    CHECK(strcmp(out, "_ON.txt") == 0);
    CHECK(web_upload_name("..hidden", out, sizeof(out), 79));
    CHECK(strcmp(out, "hidden") == 0);
    CHECK(!web_upload_name("", out, sizeof(out), 79));
    CHECK(!web_upload_name("dir/", out, sizeof(out), 79));
    CHECK(!web_upload_name("...", out, sizeof(out), 79));
}

static void test_auth(void)
{
    CHECK(web_pass_valid("abcd"));
    CHECK(web_pass_valid("with space ~!"));
    CHECK(!web_pass_valid("abc"));
    CHECK(!web_pass_valid("tab\there"));
    CHECK(!web_pass_valid("caf\xc3\xa9"));
    char p65[66];
    memset(p65, 'x', 65);
    p65[65] = 0;
    CHECK(!web_pass_valid(p65));
    p65[64] = 0;
    CHECK(web_pass_valid(p65));

    CHECK(web_same("abc", "abc"));
    CHECK(!web_same("abc", "abd"));
    CHECK(!web_same("abc", "abcd"));
    CHECK(web_same("", ""));

    // pollen:secret, and pollen:se:cret (a colon in the password).
    CHECK(web_basic_auth("Basic cG9sbGVuOnNlY3JldA==", "pollen", "secret"));
    CHECK(web_basic_auth("basic  cG9sbGVuOnNlY3JldA==", "pollen", "secret"));
    CHECK(web_basic_auth("Basic cG9sbGVuOnNlOmNyZXQ=", "pollen", "se:cret"));
    CHECK(!web_basic_auth("Basic cG9sbGVuOnNlY3JldA==", "pollen", "secreT"));
    CHECK(!web_basic_auth("Basic cG9sbGVuOnNlY3JldA==", "admin", "secret"));
    CHECK(!web_basic_auth("Bearer cG9sbGVuOnNlY3JldA==", "pollen", "secret"));
    CHECK(!web_basic_auth("Basic cG9sbGVu", "pollen", ""));     // no colon
    CHECK(!web_basic_auth("Basic !!!!", "pollen", "secret"));
    CHECK(!web_basic_auth("", "pollen", "secret"));

    CHECK(web_host_ok("192.168.250.1", ""));
    CHECK(web_host_ok("192.168.251.1:80", ""));
    CHECK(web_host_ok("Pollen.Local", ""));
    CHECK(web_host_ok("pollen.local:80", "10.0.0.5"));
    CHECK(web_host_ok("10.0.0.5", "10.0.0.5"));
    CHECK(web_host_ok("10.0.0.5:80", "10.0.0.5"));
    CHECK(!web_host_ok("10.0.0.5", ""));
    CHECK(!web_host_ok("10.0.0.50", "10.0.0.5"));
    CHECK(!web_host_ok("pollen.local:8080", ""));
    CHECK(!web_host_ok("evil.example.com", "10.0.0.5"));
    CHECK(!web_host_ok("pollen.local.evil.com", ""));
    CHECK(!web_host_ok("", ""));
    CHECK(!web_host_ok(":80", ""));
}

// Multipart: records what the parser hands over.
static char got_field[4][WEB_MP_FIELD_MAX];
static char got_file[4][WEB_MP_FILENAME_MAX];
static bool got_is_file[4];
static char got_data[4][256];
static size_t got_len[4];
static int parts, ended;
static int stop_at = -1;

static bool mp_begin(void *user, const char *field, const char *filename)
{
    (void)user;
    if (parts >= 4) {
        return false;
    }
    snprintf(got_field[parts], sizeof(got_field[0]), "%s", field);
    got_is_file[parts] = filename != NULL;
    snprintf(got_file[parts], sizeof(got_file[0]), "%s", filename ? filename : "");
    got_len[parts] = 0;
    parts++;
    return true;
}

static bool mp_data(void *user, const uint8_t *data, size_t n)
{
    (void)user;
    int p = parts - 1;
    if (p == stop_at) {
        return false;
    }
    CHECK(got_len[p] + n <= sizeof(got_data[0]));
    if (got_len[p] + n <= sizeof(got_data[0])) {
        memcpy(got_data[p] + got_len[p], data, n);
        got_len[p] += n;
    }
    return true;
}

static bool mp_end(void *user)
{
    (void)user;
    ended++;
    return true;
}

static const web_mp_ops mp_ops = {mp_begin, mp_data, mp_end};

static void mp_reset(void)
{
    memset(got_len, 0, sizeof(got_len));
    parts = ended = 0;
    stop_at = -1;
}

static const char body[] =
    "--XyZ\r\n"
    "Content-Disposition: form-data; name=\"t\"\r\n"
    "\r\n"
    "tok123\r\n"
    "--XyZ\r\n"
    "Content-Disposition: form-data; name=\"f\"; filename=\"C:\\\\dir\\\\a \\\"q\\\".txt\"\r\n"
    "Content-Type: application/octet-stream\r\n"
    "\r\n"
    "line1\r\n\r\n--Xy not it\r\n--X\r\r\n-\r\n"
    "--XyZ--\r\n"
    "epilogue";

static const char file_data[] = "line1\r\n\r\n--Xy not it\r\n--X\r\r\n-";

static void check_body(void)
{
    CHECK_EQ(parts, 2);
    CHECK_EQ(ended, 2);
    CHECK(strcmp(got_field[0], "t") == 0);
    CHECK(!got_is_file[0]);
    CHECK_EQ(got_len[0], 6);
    CHECK(memcmp(got_data[0], "tok123", 6) == 0);
    CHECK(strcmp(got_field[1], "f") == 0);
    CHECK(got_is_file[1]);
    CHECK(strcmp(got_file[1], "C:\\dir\\a \"q\".txt") == 0);
    CHECK_EQ(got_len[1], sizeof(file_data) - 1);
    CHECK(memcmp(got_data[1], file_data, sizeof(file_data) - 1) == 0);
}

static void test_multipart(void)
{
    static web_mp m;
    CHECK(!web_mp_init(&m, "application/x-www-form-urlencoded", &mp_ops, NULL));
    CHECK(!web_mp_init(&m, "multipart/form-data", &mp_ops, NULL));
    CHECK(!web_mp_init(&m, "multipart/form-data; boundary=", &mp_ops, NULL));
    char longb[120];
    snprintf(longb, sizeof(longb), "multipart/form-data; boundary=%071d", 0);
    CHECK(!web_mp_init(&m, longb, &mp_ops, NULL));

    // Whole.
    mp_reset();
    CHECK(web_mp_init(&m, "multipart/form-data; boundary=XyZ", &mp_ops, NULL));
    CHECK_EQ(web_mp_feed(&m, (const uint8_t *)body, sizeof(body) - 1), WEB_MP_DONE);
    check_body();

    // A byte at a time, with a quoted boundary.
    mp_reset();
    CHECK(web_mp_init(&m, "Multipart/Form-Data; charset=x; boundary=\"XyZ\"", &mp_ops, NULL));
    web_mp_result r = WEB_MP_MORE;
    for (size_t i = 0; i < sizeof(body) - 1; i++) {
        r = web_mp_feed(&m, (const uint8_t *)body + i, 1);
        if (r != WEB_MP_MORE) {
            break;
        }
    }
    CHECK_EQ(r, WEB_MP_DONE);
    check_body();

    // Every split in two.
    for (size_t cut = 1; cut < sizeof(body) - 1; cut++) {
        mp_reset();
        web_mp_init(&m, "multipart/form-data; boundary=XyZ", &mp_ops, NULL);
        r = web_mp_feed(&m, (const uint8_t *)body, cut);
        if (r == WEB_MP_MORE) {
            r = web_mp_feed(&m, (const uint8_t *)body + cut, sizeof(body) - 1 - cut);
        }
        CHECK_EQ(r, WEB_MP_DONE);
        CHECK_EQ(got_len[1], sizeof(file_data) - 1);
        CHECK_EQ(ended, 2);
    }

    // A preamble, an empty file field, a part with no headers.
    static const char b2[] =
        "ignored\r\n--b\r\n"
        "Content-Disposition: form-data; name=f; filename=\"\"\r\n\r\n"
        "\r\n--b  \r\n"
        "\r\nxyz\r\n--b--";
    mp_reset();
    CHECK(web_mp_init(&m, "multipart/form-data; boundary=b", &mp_ops, NULL));
    CHECK_EQ(web_mp_feed(&m, (const uint8_t *)b2, sizeof(b2) - 1), WEB_MP_DONE);
    CHECK_EQ(parts, 2);
    CHECK(strcmp(got_field[0], "f") == 0);
    CHECK(got_is_file[0]);
    CHECK_EQ(got_file[0][0], 0);
    CHECK_EQ(got_len[0], 0);
    CHECK_EQ(got_field[1][0], 0);
    CHECK(!got_is_file[1]);
    CHECK_EQ(got_len[1], 3);

    // Cut short: never done.
    mp_reset();
    web_mp_init(&m, "multipart/form-data; boundary=XyZ", &mp_ops, NULL);
    CHECK_EQ(web_mp_feed(&m, (const uint8_t *)body, 60), WEB_MP_MORE);

    // Junk after a delimiter.
    static const char b3[] = "--b\r\n\r\nx\r\n--bjunk";
    mp_reset();
    web_mp_init(&m, "multipart/form-data; boundary=b", &mp_ops, NULL);
    CHECK_EQ(web_mp_feed(&m, (const uint8_t *)b3, sizeof(b3) - 1), WEB_MP_ERROR);

    // A callback stops it.
    mp_reset();
    stop_at = 1;
    web_mp_init(&m, "multipart/form-data; boundary=XyZ", &mp_ops, NULL);
    CHECK_EQ(web_mp_feed(&m, (const uint8_t *)body, sizeof(body) - 1), WEB_MP_ERROR);

    // Headers too long.
    static char b4[WEB_MP_HEADER_MAX + 64];
    strcpy(b4, "--b\r\nX: ");
    memset(b4 + 8, 'a', WEB_MP_HEADER_MAX);
    b4[8 + WEB_MP_HEADER_MAX] = 0;
    mp_reset();
    web_mp_init(&m, "multipart/form-data; boundary=b", &mp_ops, NULL);
    CHECK_EQ(web_mp_feed(&m, (const uint8_t *)b4, strlen(b4)), WEB_MP_ERROR);
}

void test_webform(void)
{
    test_escape();
    test_decode();
    test_names();
    test_auth();
    test_multipart();
}
