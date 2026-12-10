// SPDX-License-Identifier: GPL-3.0-or-later
// The FAT partition "storage" on internal flash, mounted at /data with
// inbox/ and outbox/, and the storage task that writes received files.
//
// The storage_put_* calls are made from the irda task only. They never touch
// the flash: they fill buffers in PSRAM and queue them to the storage task,
// since flash writes stall the cache.
#ifndef STORAGE_H
#define STORAGE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define STORAGE_BASE  "/data"
#define STORAGE_INBOX STORAGE_BASE "/inbox"
#define STORAGE_OUTBOX STORAGE_BASE "/outbox"

// Mounts the partition, makes inbox/ and outbox/ and starts the storage
// task. False if it won't mount; it isn't formatted then, Puts are refused
// and storage_format can be asked for.
bool storage_init(void);
// Mounted and not being formatted.
bool storage_available(void);
// Formats the partition from the storage task, erasing everything on it.
// Call with no Put or send under way. Logs the result; storage_available
// turns true when it's done. False if it couldn't be queued.
bool storage_format(void);

// The obex_ops Put callbacks, same meanings and return codes.
int storage_put_begin(const char *name, const char *type, int64_t length);
void storage_put_data(const uint8_t *data, size_t n);
void storage_put_end(bool ok);
int storage_put_ready(void);

#endif
