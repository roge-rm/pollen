// SPDX-License-Identifier: GPL-3.0-or-later
// The FAT partition "storage" on internal flash, mounted at /data with
// inbox/ and outbox/, and the storage task that writes received files.
//
// The storage_put_* calls are made from the irda task only. They never touch
// the flash: they fill buffers in PSRAM and queue them to the storage task,
// since flash writes stall the cache.
//
// The volume is also a USB drive (usbdrive.h), and only one side has it at a
// time. With a USB host attached it's the host's, unmounted here, whenever
// nothing on the S3 holds it. Anything that uses files under /data holds it
// with storage_acquire until it's done, and waits for storage_owned first:
// taking it back waits until the host has stopped writing for a second (10 s
// at most). A second after the last release the host gets it back with a
// media change, so it rereads the FAT.
#ifndef STORAGE_H
#define STORAGE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define STORAGE_BASE  "/data"
#define STORAGE_INBOX STORAGE_BASE "/inbox"
#define STORAGE_OUTBOX STORAGE_BASE "/outbox"
// A web upload is written here, then renamed into outbox/. Removed at
// each mount.
#define STORAGE_UPLOAD_TEMP STORAGE_BASE "/.upload.part"

// Mounts the partition, makes inbox/ and outbox/ and starts the USB drive
// (only if usb_device, Computer mode) and the storage task. False if it
// won't mount; it isn't formatted then, Puts are refused and storage_format
// can be asked for, or a computer can format it over USB. Received files go
// to the flash drive's inbox instead when usbhost.h says so.
bool storage_init(bool usb_device);
// Mounted here and not being formatted.
bool storage_available(void);
// Free space in KB as of the last mount or received file, UINT32_MAX if not
// known yet. Any task.
uint32_t storage_free_kb(void);
// The volume's size in KB as of the last mount, UINT32_MAX if not known.
uint32_t storage_total_kb(void);
// Reads the free space again, after a file was written or deleted outside
// the storage task. Call holding the volume.
void storage_refresh_free(void);
// Formats the partition from the storage task, erasing everything on it.
// Call holding the volume (storage_owned), with no Put or send under way.
// The storage task releases that hold when it's done; if this returns false
// (couldn't be queued) the caller does. Logs the result; storage_available
// turns true when it's done.
bool storage_format(void);

// A hold on the volume, counted, from any task. Returns at once; files can
// be used once storage_owned is true. Each needs a storage_release.
void storage_acquire(void);
void storage_release(void);
// The S3 has the volume: mounted if storage_available.
bool storage_owned(void);
// storage_acquire, then waits up to ms for storage_owned. On a timeout the
// hold is released and it returns false. Not from the irda task.
bool storage_acquire_wait(uint32_t ms);

typedef struct {
    bool host;          // a USB host is attached and awake
    bool host_has;      // the host has the volume
    bool owned;         // the S3 has it
    bool available;
    int users;          // holds
} storage_state;
void storage_status(storage_state *st);

// The obex_ops Put callbacks, same meanings and return codes. put_begin
// takes a hold and answers OBEX_WAIT until the volume is back; the Put
// keeps the hold until the storage task has closed its file.
int storage_put_begin(const char *name, const char *type, int64_t length);
void storage_put_data(const uint8_t *data, size_t n);
void storage_put_end(bool ok);
int storage_put_ready(void);
// After obex_reset: drops the hold of a put_begin still waiting for the volume.
void storage_put_abandon(void);

#endif
