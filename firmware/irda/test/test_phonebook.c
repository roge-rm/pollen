// SPDX-License-Identifier: GPL-3.0-or-later
// Phone book parsing, dial routing and rewriting.
#include <string.h>
#include "check.h"
#include "phonebook.h"

static bool parse(const char *line, phonebook_entry *e)
{
    return phonebook_parse_line(line, strlen(line), e);
}

static void test_lines(void)
{
    phonebook_entry e;
    CHECK(parse("5551000 bbs.example.com:2323 Some BBS", &e));
    CHECK(strcmp(e.number, "5551000") == 0);
    CHECK(strcmp(e.host, "bbs.example.com") == 0);
    CHECK_EQ(e.port, 2323);
    CHECK(!e.raw);
    CHECK(strcmp(e.name, "Some BBS") == 0);

    CHECK(parse("  555-1001\tother.org  raw  The  Other one  \r", &e));
    CHECK(strcmp(e.number, "555-1001") == 0);
    CHECK(strcmp(e.host, "other.org") == 0);
    CHECK_EQ(e.port, 23);
    CHECK(e.raw);
    CHECK(strcmp(e.name, "The  Other one") == 0);

    // No name: the host.
    CHECK(parse("1 host.net:23", &e));
    CHECK(strcmp(e.name, "host.net") == 0);
    CHECK(parse("1 host.net RAW", &e));
    CHECK(e.raw);
    CHECK(strcmp(e.name, "host.net") == 0);

    CHECK(!parse("# 5551000 bbs.example.com", &e));
    CHECK(!parse("   #x", &e));
    CHECK(!parse("", &e));
    CHECK(!parse("5551000", &e));
    CHECK(!parse("strict on", &e));
    CHECK(!parse("abc host.net", &e));          // no digits
    CHECK(!parse("1 host.net:0", &e));
    CHECK(!parse("1 host.net:65536", &e));
    CHECK(!parse("1 host.net:", &e));
    CHECK(!parse("1 host.net:2x", &e));
    CHECK(!parse("1 :23", &e));
    CHECK(parse("1 host.net:65535", &e));
    CHECK_EQ(e.port, 65535);

    // A long name is cut.
    CHECK(parse("1 h 0123456789012345678901234567890123456789012345", &e));
    CHECK_EQ(strlen(e.name), PHONEBOOK_NAME - 1);

    char out[160];
    CHECK(parse("555-1001 other.org raw The Other", &e));
    phonebook_format(&e, out, sizeof(out));
    CHECK(strcmp(out, "555-1001 other.org:23 raw The Other") == 0);
}

static void test_file(void)
{
    static phonebook pb;
    const char *text = "# comment\r\n5551000 a.org A\r\nstrict on\nnonsense\n5551001 b.org:99 raw B";
    phonebook_parse(&pb, text, strlen(text));
    CHECK_EQ(pb.count, 2);
    CHECK(pb.strict);
    CHECK(strcmp(pb.e[0].name, "A") == 0);
    CHECK(strcmp(pb.e[1].host, "b.org") == 0);
    CHECK(pb.e[1].raw);

    phonebook_parse(&pb, phonebook_example, strlen(phonebook_example));
    CHECK_EQ(pb.count, 0);
    CHECK(!pb.strict);

    // 64 entries at most.
    static char big[8192];
    size_t len = 0;
    for (int i = 0; i < 70; i++) {
        len += (size_t)snprintf(big + len, sizeof(big) - len, "%d h%d.org\n", 1000 + i, i);
    }
    phonebook_parse(&pb, big, len);
    CHECK_EQ(pb.count, PHONEBOOK_MAX);
    CHECK(strcmp(pb.e[63].host, "h63.org") == 0);
}

static void test_route(void)
{
    static phonebook pb;
    const char *text = "555-1000 a.org:2323 Alpha\n*70 b.org Beta\n";
    phonebook_parse(&pb, text, strlen(text));
    phonebook_entry e;

    CHECK(phonebook_same_number("555-1000", "T5551000"));
    CHECK(phonebook_same_number("555 1000", "P,555-1000"));
    CHECK(!phonebook_same_number("5551000", "55510000"));
    CHECK(!phonebook_same_number("", ""));
    CHECK(!phonebook_same_number("T", "P"));

    CHECK_EQ(phonebook_route_dial(&pb, "T555-1000", &e), PHONEBOOK_BBS);
    CHECK(strcmp(e.host, "a.org") == 0);
    CHECK_EQ(e.port, 2323);
    CHECK(strcmp(e.name, "Alpha") == 0);
    CHECK_EQ(phonebook_route_dial(&pb, "T 555 1000", &e), PHONEBOOK_BBS);
    CHECK_EQ(phonebook_route_dial(&pb, "T*70", &e), PHONEBOOK_BBS);
    CHECK(strcmp(e.name, "Beta") == 0);
    CHECK_EQ(phonebook_route_dial(&pb, "T5551234", &e), PHONEBOOK_PPP);
    CHECK_EQ(phonebook_route_dial(&pb, "T9,W5551234", &e), PHONEBOOK_PPP);
    CHECK_EQ(phonebook_route_dial(NULL, "T5551000", &e), PHONEBOOK_PPP);
    pb.strict = true;
    CHECK_EQ(phonebook_route_dial(&pb, "T5551234", &e), PHONEBOOK_REFUSE);
    CHECK_EQ(phonebook_route_dial(&pb, "T5551000", &e), PHONEBOOK_BBS);

    // Hosts go straight there, strict or not.
    CHECK_EQ(phonebook_route_dial(&pb, "T bbs.example.com:2323", &e), PHONEBOOK_BBS);
    CHECK(strcmp(e.host, "bbs.example.com") == 0);
    CHECK_EQ(e.port, 2323);
    CHECK(strcmp(e.name, "bbs.example.com") == 0);
    CHECK(!e.raw);
    CHECK_EQ(phonebook_route_dial(&pb, "Ttelehack.com", &e), PHONEBOOK_BBS);
    CHECK(strcmp(e.host, "telehack.com") == 0);
    CHECK_EQ(e.port, 23);
    CHECK_EQ(phonebook_route_dial(&pb, "T10.0.0.5:6400", &e), PHONEBOOK_BBS);
    CHECK(strcmp(e.host, "10.0.0.5") == 0);
    CHECK_EQ(e.port, 6400);
    CHECK_EQ(phonebook_route_dial(&pb, "localhost", &e), PHONEBOOK_BBS);
    CHECK(strcmp(e.host, "localhost") == 0);
    // Hosts that can't be used: NO CARRIER.
    CHECK_EQ(phonebook_route_dial(&pb, "T host.org:99999", &e), PHONEBOOK_REFUSE);
    CHECK_EQ(phonebook_route_dial(&pb, "T :23", &e), PHONEBOOK_REFUSE);
    CHECK_EQ(phonebook_route_dial(&pb, "T host org", &e), PHONEBOOK_REFUSE);
    pb.strict = false;
    CHECK_EQ(phonebook_route_dial(&pb, "T host.org:99999", &e), PHONEBOOK_REFUSE);
}

static void test_rewrite(void)
{
    char out[512];
    int removed = -1;
    const char *text = "# top\n555-1000 a.org A\nstrict off\n\n5551001 b.org B\n# end";
    long n = phonebook_rewrite(text, strlen(text), out, sizeof(out), "5551000",
                               "5551000 c.org:24 C", -1, &removed);
    CHECK(n > 0);
    out[n > 0 ? n : 0] = 0;
    CHECK_EQ(removed, 1);
    CHECK(strcmp(out, "# top\nstrict off\n\n5551001 b.org B\n# end\n5551000 c.org:24 C\n") == 0);

    n = phonebook_rewrite(text, strlen(text), out, sizeof(out), "555 1001", NULL, 1, &removed);
    out[n > 0 ? n : 0] = 0;
    CHECK_EQ(removed, 1);
    CHECK(strcmp(out, "# top\n555-1000 a.org A\nstrict on\n\n# end\n") == 0);

    // Nothing to delete; a strict line added at the end, CRLF kept.
    const char *crlf = "# x\r\n1 a.org\r\n";
    n = phonebook_rewrite(crlf, strlen(crlf), out, sizeof(out), "2", NULL, 1, &removed);
    out[n > 0 ? n : 0] = 0;
    CHECK_EQ(removed, 0);
    CHECK(strcmp(out, "# x\r\n1 a.org\r\nstrict on\r\n") == 0);

    // Two strict lines: the first is set, the second goes.
    const char *two = "strict on\nstrict on\n";
    n = phonebook_rewrite(two, strlen(two), out, sizeof(out), NULL, NULL, 0, NULL);
    out[n > 0 ? n : 0] = 0;
    CHECK(strcmp(out, "strict off\n") == 0);

    // An empty file.
    n = phonebook_rewrite("", 0, out, sizeof(out), NULL, "1 a.org A", -1, NULL);
    out[n > 0 ? n : 0] = 0;
    CHECK(strcmp(out, "1 a.org A\n") == 0);

    // Too small.
    CHECK_EQ(phonebook_rewrite(text, strlen(text), out, 10, NULL, NULL, -1, NULL), -1);
}

void test_phonebook(void)
{
    test_lines();
    test_file();
    test_route();
    test_rewrite();
}
