// SPDX-License-Identifier: GPL-3.0-or-later
// Devices paired for the secure IR link, kept in NVS `pollen`/`pairs`
// (pairlist.h has the rules). Keys only leave here for the TLS handshake
// and, once, for the screen when a device is paired.
//
// Threading: pair_init from app_main, then any task. pair_new, pair_forget
// and pair_rename write flash, so not from a task with its stack in PSRAM.
#ifndef PAIR_H
#define PAIR_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "pairlist.h"

bool pair_init(void);

int pair_count(void);
// Copies the names, returns how many.
int pair_names(char names[PAIR_MAX][PAIR_ID_MAX + 1]);

// Pairs a new device under the next free name. On OK, id and key are
// filled; the caller shows the key once and wipes it.
pair_result pair_new(char id[PAIR_ID_MAX + 1], uint8_t key[PAIR_KEY_LEN]);
pair_result pair_forget(const char *id);
pair_result pair_rename(const char *from, const char *to);

// The key for a paired name, or false; key may be NULL.
bool pair_key(const uint8_t *id, size_t len, uint8_t key[PAIR_KEY_LEN]);

// Called after any change to the list, to drop session tickets, since
// they're bound to names. Set once by tls.c before anything else uses
// pairing.
void pair_on_change(void (*fn)(void));

#endif
