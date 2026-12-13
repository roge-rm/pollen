// SPDX-License-Identifier: GPL-3.0-or-later
// Pairing for the secure IR link (firmware/s3/main/pairlist.c).
#include <string.h>
#include "check.h"
#include "pairlist.h"

static int b32_is(const char *in, const char *want)
{
    char out[64];
    size_t n = pairlist_base32((const uint8_t *)in, strlen(in), out, sizeof(out));
    return n == strlen(want) && strcmp(out, want) == 0;
}

static void test_base32(void)
{
    // RFC 4648 test vectors with the padding left off.
    CHECK(b32_is("", ""));
    CHECK(b32_is("f", "MY"));
    CHECK(b32_is("fo", "MZXQ"));
    CHECK(b32_is("foo", "MZXW6"));
    CHECK(b32_is("foob", "MZXW6YQ"));
    CHECK(b32_is("fooba", "MZXW6YTB"));
    CHECK(b32_is("foobar", "MZXW6YTBOI"));

    // 128 bits are 26 characters, the last with its 2 low bits zero.
    uint8_t key[PAIR_KEY_LEN];
    memset(key, 0xff, sizeof(key));
    char out[PAIR_KEY_CHARS + 1];
    CHECK_EQ(pairlist_base32(key, sizeof(key), out, sizeof(out)), 26);
    CHECK(strcmp(out, "77777777777777777777777774") == 0);
    memset(key, 0, sizeof(key));
    pairlist_base32(key, sizeof(key), out, sizeof(out));
    CHECK(strcmp(out, "AAAAAAAAAAAAAAAAAAAAAAAAAA") == 0);
    // Too small for it and the NUL.
    CHECK_EQ(pairlist_base32(key, sizeof(key), out, 26), 0);

    for (int i = 0; i < PAIR_KEY_LEN; i++) {
        key[i] = (uint8_t)(i * 17 + 3);
    }
    char l1[PAIR_KEY_LINE], l2[PAIR_KEY_LINE];
    pairlist_base32(key, sizeof(key), out, sizeof(out));
    pairlist_key_lines(key, l1, l2);
    CHECK_EQ(strlen(l1), 19);
    CHECK_EQ(strlen(l2), 12);
    char joined[40];
    size_t o = 0;
    for (const char *p = l1; *p; p++) {
        if (*p != ' ') {
            joined[o++] = *p;
        }
    }
    for (const char *p = l2; *p; p++) {
        if (*p != ' ') {
            joined[o++] = *p;
        }
    }
    joined[o] = 0;
    CHECK(strcmp(joined, out) == 0);
    CHECK(l1[4] == ' ' && l1[9] == ' ' && l1[14] == ' ' && l2[4] == ' ' && l2[9] == ' ');
}

static void test_names(void)
{
    CHECK(pairlist_name_ok("dana-1"));
    CHECK(pairlist_name_ok("a"));
    CHECK(pairlist_name_ok("0123456789abcdef"));
    CHECK(!pairlist_name_ok(""));
    CHECK(!pairlist_name_ok("0123456789abcdefg"));
    CHECK(!pairlist_name_ok("Dana"));
    CHECK(!pairlist_name_ok("dana 1"));
    CHECK(!pairlist_name_ok("dana_1"));
    CHECK(!pairlist_name_ok("dané"));

    char s[20];
    pairlist_sanitise((const uint8_t *)"dana-1", 6, s, sizeof(s));
    CHECK(strcmp(s, "dana-1") == 0);
    pairlist_sanitise((const uint8_t *)"a\nb\x80", 4, s, sizeof(s));
    CHECK(strcmp(s, "a?b?") == 0);
    pairlist_sanitise((const uint8_t *)"abcdefghijklmnopqrstuvwxyz", 26, s, 10);
    CHECK(strcmp(s, "abcdef...") == 0);
    pairlist_sanitise((const uint8_t *)"abcdefghi", 9, s, 10);
    CHECK(strcmp(s, "abcdefghi") == 0);
    pairlist_sanitise((const uint8_t *)"", 0, s, sizeof(s));
    CHECK(strcmp(s, "") == 0);
}

static void test_list(void)
{
    pair_list l;
    memset(&l, 0, sizeof(l));
    uint8_t key[PAIR_KEY_LEN];
    memset(key, 0xa5, sizeof(key));
    char name[PAIR_ID_MAX + 1];

    CHECK(pairlist_next_name(&l, name));
    CHECK(strcmp(name, "dana-1") == 0);
    CHECK_EQ(pairlist_add(&l, name, key), PAIR_OK);
    CHECK(pairlist_next_name(&l, name));
    CHECK(strcmp(name, "dana-2") == 0);
    CHECK_EQ(pairlist_add(&l, "dana-1", key), PAIR_TAKEN);
    CHECK_EQ(pairlist_add(&l, "Dana", key), PAIR_BADNAME);
    CHECK_EQ(pairlist_add(&l, "dana-3", key), PAIR_OK);
    // The gap is used first.
    CHECK(pairlist_next_name(&l, name));
    CHECK(strcmp(name, "dana-2") == 0);

    CHECK_EQ(pairlist_find(&l, (const uint8_t *)"dana-3", 6), 1);
    CHECK_EQ(pairlist_find(&l, (const uint8_t *)"dana-3x", 6), 1);
    CHECK_EQ(pairlist_find(&l, (const uint8_t *)"dana-", 5), -1);
    CHECK_EQ(pairlist_find(&l, (const uint8_t *)"dana-3x", 7), -1);
    CHECK(memcmp(l.dev[1].key, key, sizeof(key)) == 0);

    CHECK_EQ(pairlist_rename(&l, "dana-3", "office"), PAIR_OK);
    CHECK_EQ(pairlist_find(&l, (const uint8_t *)"office", 6), 1);
    CHECK_EQ(pairlist_rename(&l, "office", "dana-1"), PAIR_TAKEN);
    CHECK_EQ(pairlist_rename(&l, "office", "Office"), PAIR_BADNAME);
    CHECK_EQ(pairlist_rename(&l, "nobody", "x"), PAIR_MISSING);
    CHECK_EQ(pairlist_rename(&l, "office", "office"), PAIR_OK);
    CHECK(pairlist_valid(&l));

    CHECK_EQ(pairlist_remove(&l, "dana-1"), PAIR_OK);
    CHECK_EQ(l.count, 1);
    CHECK(strcmp(l.dev[0].id, "office") == 0);
    // The freed entry is wiped, key and all.
    static const pair_dev zero;
    CHECK(memcmp(&l.dev[1], &zero, sizeof(zero)) == 0);
    CHECK_EQ(pairlist_remove(&l, "dana-1"), PAIR_MISSING);

    // Eight at most; next_name still finds one.
    memset(&l, 0, sizeof(l));
    for (int i = 0; i < PAIR_MAX; i++) {
        CHECK(pairlist_next_name(&l, name));
        CHECK_EQ(pairlist_add(&l, name, key), PAIR_OK);
    }
    CHECK(pairlist_next_name(&l, name));
    CHECK(strcmp(name, "dana-9") == 0);
    CHECK_EQ(pairlist_add(&l, name, key), PAIR_FULL);
    CHECK(pairlist_valid(&l));

    // A blob that doesn't hold together.
    pair_list bad = l;
    bad.count = PAIR_MAX + 1;
    CHECK(!pairlist_valid(&bad));
    bad = l;
    memcpy(bad.dev[2].id, bad.dev[1].id, sizeof(bad.dev[1].id));
    CHECK(!pairlist_valid(&bad));
    bad = l;
    memset(bad.dev[0].id, 'a', sizeof(bad.dev[0].id));
    CHECK(!pairlist_valid(&bad));
    bad = l;
    bad.dev[0].id[0] = 0;
    CHECK(!pairlist_valid(&bad));
}

void test_pairlist(void)
{
    test_base32();
    test_names();
    test_list();
}
