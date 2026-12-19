// SPDX-License-Identifier: GPL-3.0-or-later
// PalmDOC databases (type TEXt, creator REAd) as Doc readers such as
// CSpotRun and TealDoc read them: record 0 with the header, the text in
// records of 4096 bytes with PalmDOC compression (version 2), then one
// record per bookmark (16-byte name, 4-byte offset, the TealDoc and
// CSpotRun layout). Pure C, host tested.
#ifndef PALMDOC_H
#define PALMDOC_H

#include <stddef.h>
#include <stdint.h>

#define PD_RECORD 4096          // text bytes per record, before compression
#define PD_NAME_MAX 31          // database name, bytes
#define PD_MARK_NAME 16         // bookmark name with its NUL
#define PD_PALM_EPOCH 2082844800u   // seconds from 1904-01-01 to 1970-01-01

typedef struct {
    uint32_t off;               // into the text
    char name[PD_MARK_NAME];    // NUL ended, Windows-1252
} pd_mark;

// The compressor's match finder: a hash chain over one record.
typedef struct {
    int16_t head[1024];
    int16_t prev[PD_RECORD];
} pd_work;

// Compresses n bytes (PD_RECORD at most) into out, which needs
// PD_RECORD + PD_RECORD / 8 + 8 bytes. Returns the bytes written.
size_t pd_compress(const uint8_t *in, size_t n, uint8_t *out, pd_work *w);

// Palm time for a local date and time (year from 1904, month 1 to 12).
uint32_t pd_time(int year, int month, int day, int hour, int min, int sec);

// The most a database of len text bytes and nmarks bookmarks takes.
size_t pd_max_size(size_t len, int nmarks);

// Writes the database to out: name (Windows-1252, cut to PD_NAME_MAX
// bytes), the text, bookmarks in order, dates in Palm time (seconds since
// 1904). Returns its size, 0 if it doesn't fit size.
size_t pd_build(const char *name, const uint8_t *text, size_t len, const pd_mark *marks, int nmarks,
                uint32_t palm_time, pd_work *w, uint8_t *out, size_t size);

#endif
