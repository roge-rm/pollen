// SPDX-License-Identifier: GPL-3.0-or-later
// FAT-safe names and paths from firmware/s3/main/fatname.c.
#include <string.h>
#include "check.h"
#include "fatname.h"
#include "obex.h"

static const char *safe(const char *in, size_t max_units, bool *cut)
{
    static char out[300];
    fat_safe_name(in, out, sizeof(out), max_units, cut);
    return out;
}

static void test_names(void)
{
    bool cut;
    CHECK(strcmp(safe("Memo.txt", 79, &cut), "Memo.txt") == 0);
    CHECK(!cut);
    CHECK(strcmp(safe("a/b:c*?\"<>|\\d\x01.txt", 79, &cut), "a_b_c_______d_.txt") == 0);
    CHECK(strcmp(safe(" ..hidden. ", 79, &cut), "hidden") == 0);
    CHECK(strcmp(safe("...", 79, &cut), "") == 0);
    // DOS device names, any case, with or without an extension.
    CHECK(strcmp(safe("CON", 79, &cut), "_ON") == 0);
    CHECK(strcmp(safe("nul.txt", 79, &cut), "_ul.txt") == 0);
    CHECK(strcmp(safe("Com1.vcf", 79, &cut), "_om1.vcf") == 0);
    CHECK(strcmp(safe("LPT9", 79, &cut), "_PT9") == 0);
    CHECK(strcmp(safe("aux .x", 79, &cut), "_ux .x") == 0);
    CHECK(strcmp(safe("COM0", 79, &cut), "COM0") == 0);
    CHECK(strcmp(safe("CONSOLE.txt", 79, &cut), "CONSOLE.txt") == 0);
    CHECK(strcmp(safe("LPT10", 79, &cut), "LPT10") == 0);
    // Cut to the unit limit, keeping the extension.
    char longname[200];
    memset(longname, 'a', 150);
    strcpy(longname + 150, ".prc");
    const char *s = safe(longname, OBEX_NAME_UNITS, &cut);
    CHECK(cut);
    CHECK_EQ(strlen(s), OBEX_NAME_UNITS);
    CHECK(strcmp(s + OBEX_NAME_UNITS - 4, ".prc") == 0);
    // Four-byte characters are two units and aren't split.
    char emoji[200] = "";
    for (int i = 0; i < 6; i++) {
        strcat(emoji, "\xf0\x9f\x98\x80");
    }
    strcat(emoji, ".txt");
    s = safe(emoji, 9, &cut);
    CHECK(cut);
    CHECK(strcmp(s, "\xf0\x9f\x98\x80\xf0\x9f\x98\x80.txt") == 0);
    // A small out buffer cuts at a character too.
    char small[6];
    fat_safe_name("ab\xe6\x97\xa5\xe6\x97\xa5", small, sizeof(small), 79, &cut);
    CHECK(cut);
    CHECK(strcmp(small, "ab\xe6\x97\xa5") == 0);
}

static void test_paths(void)
{
    CHECK(fat_path_ok("inbox/Memo.txt"));
    CHECK(fat_path_ok("inbox/Memo..txt"));
    CHECK(fat_path_ok("outbox/..x/a"));
    CHECK(!fat_path_ok(".."));
    CHECK(!fat_path_ok("../x"));
    CHECK(!fat_path_ok("inbox/../../x"));
    CHECK(!fat_path_ok("inbox/.."));
}

void test_fatname(void)
{
    test_names();
    test_paths();
}
