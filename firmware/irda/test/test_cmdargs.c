// SPDX-License-Identifier: GPL-3.0-or-later
// Console word splitting from firmware/s3/main/cmdargs.c.
#include <string.h>
#include "check.h"
#include "cmdargs.h"

static int split(const char *text, char **argv, bool *quoted, int max)
{
    static char line[200];
    strcpy(line, text);
    return cmdargs_split(line, argv, quoted, max);
}

void test_cmdargs(void)
{
    char *argv[4];
    bool q[4];
    CHECK_EQ(split("", argv, q, 4), 0);
    CHECK_EQ(split("   \t ", argv, q, 4), 0);
    CHECK_EQ(split("off", argv, q, 4), 1);
    CHECK(strcmp(argv[0], "off") == 0 && !q[0]);

    CHECK_EQ(split("  Home   secret12 ", argv, q, 4), 2);
    CHECK(strcmp(argv[0], "Home") == 0 && strcmp(argv[1], "secret12") == 0);

    CHECK_EQ(split("\"My Home Net\" secret12", argv, q, 4), 2);
    CHECK(strcmp(argv[0], "My Home Net") == 0 && q[0]);
    CHECK(strcmp(argv[1], "secret12") == 0 && !q[1]);

    CHECK_EQ(split("Cafe \"\"", argv, q, 4), 2);
    CHECK(strcmp(argv[1], "") == 0 && q[1]);

    CHECK_EQ(split("\"off\"", argv, q, 4), 1);
    CHECK(strcmp(argv[0], "off") == 0 && q[0]);

    CHECK_EQ(split("\"pass word\"\t\"x y\"", argv, q, 4), 2);
    CHECK(strcmp(argv[0], "pass word") == 0 && strcmp(argv[1], "x y") == 0);

    // Bad quoting and too many words.
    CHECK_EQ(split("\"open", argv, q, 4), -1);
    CHECK_EQ(split("\"a\"b", argv, q, 4), -1);
    CHECK_EQ(split("a\"b\"", argv, q, 4), -1);
    CHECK_EQ(split("a b c", argv, q, 2), -1);
    CHECK_EQ(split("a b", argv, NULL, 2), 2);
}
