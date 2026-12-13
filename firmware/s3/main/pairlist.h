// SPDX-License-Identifier: GPL-3.0-or-later
// The plain parts of pairing for the secure IR link (tls.c, pair.c): device
// names, the list of paired devices and their keys, and the key as base32
// for the screen. No ESP-IDF here, so the host tests and the preview can
// use it.
#ifndef PAIRLIST_H
#define PAIRLIST_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define PAIR_MAX 8
#define PAIR_ID_MAX 16          // name length, [a-z0-9-]
#define PAIR_KEY_LEN 16         // 128-bit key
#define PAIR_KEY_CHARS 26       // the key in base32, no padding
// The key in groups of 4 split over two lines: 4 groups, then 3.
#define PAIR_KEY_LINE 20
#define PAIR_BASE "dana"        // new names are dana-1, dana-2, ...

typedef struct {
    char id[PAIR_ID_MAX + 1];
    uint8_t key[PAIR_KEY_LEN];
} pair_dev;

// Saved to NVS as it is, so the layout stays put.
typedef struct {
    uint8_t count;
    pair_dev dev[PAIR_MAX];
} pair_list;

typedef enum {
    PAIR_OK,
    PAIR_FULL,
    PAIR_BADNAME,
    PAIR_TAKEN,
    PAIR_MISSING,
    PAIR_SAVE,      // set by pair.c when NVS fails
} pair_result;

// A few words for a reply, e.g. "name taken".
const char *pairlist_result_text(pair_result r);

// RFC 4648 base32 with no padding into out. Returns the length, or 0 if
// out is too small.
size_t pairlist_base32(const uint8_t *in, size_t n, char *out, size_t size);

// The key as two lines of base32 in groups of 4.
void pairlist_key_lines(const uint8_t key[PAIR_KEY_LEN], char l1[PAIR_KEY_LINE], char l2[PAIR_KEY_LINE]);

// 1 to 16 of a-z, 0-9 and '-'.
bool pairlist_name_ok(const char *id);

// The index of the device named by the len bytes at id, or -1.
int pairlist_find(const pair_list *l, const uint8_t *id, size_t len);

// The first of dana-1, dana-2, ... not in the list. False if none is free.
bool pairlist_next_name(const pair_list *l, char out[PAIR_ID_MAX + 1]);

pair_result pairlist_add(pair_list *l, const char *id, const uint8_t key[PAIR_KEY_LEN]);
// Its key is wiped.
pair_result pairlist_remove(pair_list *l, const char *id);
pair_result pairlist_rename(pair_list *l, const char *from, const char *to);

// True if a list read back from NVS holds together.
bool pairlist_valid(const pair_list *l);

// A name the PDA sent, for the log: printable ASCII with anything else as
// '?', cut to fit with "..." after.
void pairlist_sanitise(const uint8_t *id, size_t len, char *out, size_t size);

// memset that the compiler keeps, for keys.
void pairlist_wipe(void *p, size_t n);

#endif
