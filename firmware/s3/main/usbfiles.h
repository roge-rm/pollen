// SPDX-License-Identifier: GPL-3.0-or-later
// Flash drive rules and paths with no hardware, so the host tests in
// firmware/irda/test cover them: the USB mode and where beams are saved,
// paths on the drive and the order of the drive list.
#ifndef USBFILES_H
#define USBFILES_H

#include <stdbool.h>
#include <stddef.h>

// What the native USB port does. One at a time; a change takes a restart.
typedef enum {
    USB_MODE_COMPUTER,       // a USB drive for a computer (usbdrive.h)
    USB_MODE_DRIVE,          // reads a flash drive (usbhost.h)
    USB_MODES,
} usb_mode;

// "Computer", "Flash drive".
const char *usb_mode_name(int mode);
// "computer" or "drive", any case. False for anything else.
bool usb_mode_parse(const char *s, usb_mode *mode);

// Where received beams go.
enum {
    SAVE_TO_POLLEN,
    SAVE_TO_DRIVE,
    SAVE_TO_CHOICES,
};
// "Pollen", "Drive".
const char *save_to_name(int save_to);
// A beam goes to the flash drive: Flash drive mode, set to Drive and a
// drive mounted. Pollen's own storage otherwise.
bool save_to_drive(int mode, int save_to, bool mounted);

// Paths on the drive are relative to its root: "" is the root, "Games/Palm"
// a folder in a folder. Each part is a plain name: not empty, not "." or
// "..", no '\\' or control characters, so a path can't leave the drive.
bool upath_ok(const char *rel);
// dir/name into out ("name" when dir is the root). False if it won't fit.
bool upath_join(char *out, size_t size, const char *dir, const char *name);
// Up a folder: drops the last part. The root stays the root.
void upath_up(char *rel);
// The last part, "" for the root.
const char *upath_last(const char *rel);
// name with "-n" before its extension, "memo-2.txt" for n 2. False if it
// won't fit.
bool upath_numbered(char *out, size_t size, const char *name, int n);

// A copy's temp file name, ".copying-n.part", so copies at the same time
// don't share one. False if it won't fit.
bool upath_copy_temp(char *out, size_t size, unsigned n);
// True for a name upath_copy_temp makes, so leftovers can be removed.
bool upath_is_copy_temp(const char *name);

// Left out of the drive list: dot files and the folders Windows and macOS
// put on drives.
bool udrive_hidden(const char *name);
// List order: folders first, then by name ignoring case. Like strcmp.
int udrive_order(bool a_dir, const char *a, bool b_dir, const char *b);

#endif
