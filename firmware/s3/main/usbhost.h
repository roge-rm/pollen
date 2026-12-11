// SPDX-License-Identifier: GPL-3.0-or-later
// Flash drives on the native USB port (GPIO 19/20) in Flash drive mode:
// the USB host and mass storage drivers, the drive's first FAT32 or exFAT
// volume mounted at /usb, and the USB mode and save-to settings in NVS.
//
// Anything that uses files under /usb holds the drive with usbhost_acquire
// until it's done. When the drive is pulled its reads and writes fail, and
// it's unmounted once the last hold is released.
//
// USB transfer buffers are internal DMA memory and grow to the biggest
// single read or write, so files on the drive are read and written
// USBHOST_IO_MAX bytes at a time at most.
#ifndef USBHOST_H
#define USBHOST_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "usbfiles.h"

#define USBHOST_BASE "/usb"
// Where beams are saved on the drive.
#define USBHOST_POLLEN USBHOST_BASE "/Pollen"
#define USBHOST_INBOX USBHOST_POLLEN "/inbox"
#define USBHOST_IO_MAX 4096

typedef enum {
    USBHOST_OFF,             // Computer mode
    USBHOST_NONE,            // no drive (or no 5 V on the port)
    USBHOST_MOUNTING,
    USBHOST_MOUNTED,
    USBHOST_UNREADABLE,      // a drive with no FAT32 or exFAT volume we can read
} usbhost_state;

// The settings, read once from NVS after nvs_flash_init. The mode is the
// one in use until a restart.
void usbhost_load_settings(void);
usb_mode usbhost_mode(void);
// Saves the mode for the next restart.
bool usbhost_mode_save(usb_mode mode);
// Where beams go (SAVE_TO_*), saved to NVS. Not from a task with its stack
// in PSRAM.
int usbhost_save_to(void);
bool usbhost_save_to_set(int save_to);

// Starts the USB host in Flash drive mode. Never in Computer mode.
bool usbhost_start(void);
usbhost_state usbhost_get_state(void);
bool usbhost_mounted(void);
// Changes on every mount and unmount, so a list on screen can be read again.
uint32_t usbhost_seq(void);
// Free and total space as of the mount or the last refresh, in KB,
// UINT32_MAX if not known.
uint32_t usbhost_free_kb(void);
uint32_t usbhost_total_kb(void);

// A hold on the mounted drive. False, with no hold, if none is mounted.
bool usbhost_acquire(void);
void usbhost_release(void);
// Reads the free space again. Call holding the drive.
void usbhost_refresh_free(void);
// Makes /usb/Pollen/inbox if it's not there. Holding the drive.
bool usbhost_make_inbox(void);

// Copies the file src into the folder dir under its own name, or name-1,
// name-2... if that's taken, through a temp file that's removed if it
// fails. made gets the name used. Call holding both sides (storage and the
// drive). Not from a task with its stack in PSRAM when dir is internal.
bool usbhost_copy(const char *src, const char *dir, char *made, size_t made_size);
// Removes copy temp files left in dir by a reset or a pull mid-copy.
void usbhost_clean_copies(const char *dir);

#endif
