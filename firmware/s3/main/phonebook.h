// SPDX-License-Identifier: GPL-3.0-or-later
// The phone book (phonebook.txt) and what a dialled number reaches. Pure C,
// no files or platform calls, so it's tested on the host.
//
// One entry a line: NUMBER HOST[:PORT] [raw] NAME..., e.g.
//   5551000 bbs.example.com:23 Some BBS
// Lines starting with # are comments, and "strict on" makes numbers that
// aren't listed answer NO CARRIER instead of going to the internet.
#ifndef PHONEBOOK_H
#define PHONEBOOK_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define PHONEBOOK_MAX 64
#define PHONEBOOK_NUMBER 32
#define PHONEBOOK_HOST 64
#define PHONEBOOK_NAME 40
// The file is read whole; a bigger one is cut here.
#define PHONEBOOK_FILE_MAX 16384
#define PHONEBOOK_PORT 23

typedef struct {
    char number[PHONEBOOK_NUMBER];
    char host[PHONEBOOK_HOST];
    uint16_t port;
    bool raw;                       // no Telnet handling
    char name[PHONEBOOK_NAME];      // the host if the line has no name
} phonebook_entry;

typedef struct {
    phonebook_entry e[PHONEBOOK_MAX];
    int count;
    bool strict;
} phonebook;

// Written when the file is missing.
extern const char phonebook_example[];

// One entry line; false if it isn't one (comment, strict line, too few
// words, bad port, number without digits, host too long).
bool phonebook_parse_line(const char *line, size_t len, phonebook_entry *e);
// The whole file. Entries past PHONEBOOK_MAX are left out.
void phonebook_parse(phonebook *pb, const char *text, size_t len);
// "NUMBER HOST:PORT [raw] NAME", as an entry line.
void phonebook_format(const phonebook_entry *e, char *out, size_t size);

// Numbers compare on their digits (and * #) only, so 555-1000, T5551000
// and 555 1000 are the same. Empty ones never match.
bool phonebook_same_number(const char *a, const char *b);

typedef enum {
    PHONEBOOK_PPP,      // the internet
    PHONEBOOK_BBS,      // *out is where to connect
    PHONEBOOK_REFUSE,   // NO CARRIER
} phonebook_route;

// A dial string with a letter (not a dial modifier) or a colon, after a
// leading T or P: a host to connect to straight away. Fills *out (port 23
// if none, name the host). False if it's a number. *bad is set for a host
// that can't be used (empty, too long, bad port).
bool phonebook_dial_host(const char *dialled, phonebook_entry *out, bool *bad);
// What a dial string (as typed after ATD) reaches. pb may be NULL for an
// empty phone book.
phonebook_route phonebook_route_dial(const phonebook *pb, const char *dialled,
                                     phonebook_entry *out);

// Rewrites the file's text: drops the entry lines with number del (if not
// NULL), appends add (if not NULL) as a line, and sets the strict line if
// strict is 0 or 1 (-1 leaves it). Comments and other lines stay. Returns
// the new length, or -1 if it doesn't fit in size. *removed (if not NULL)
// gets how many lines were dropped.
long phonebook_rewrite(const char *in, size_t len, char *out, size_t size, const char *del,
                       const char *add, int strict, int *removed);

#endif
