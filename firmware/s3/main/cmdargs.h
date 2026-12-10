// SPDX-License-Identifier: GPL-3.0-or-later
// Splits a console line into words. Words are separated by spaces or tabs;
// double quotes hold a word with spaces, or an empty one ("").
#ifndef CMDARGS_H
#define CMDARGS_H

#include <stdbool.h>

// Splits line in place into at most max words. quoted[i], if quoted isn't
// NULL, says word i was in quotes. Returns the number of words, or -1 for
// an unclosed quote or more than max words.
int cmdargs_split(char *line, char **argv, bool *quoted, int max);

#endif
