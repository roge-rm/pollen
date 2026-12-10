// SPDX-License-Identifier: GPL-3.0-or-later
// The storage partition as a USB mass-storage drive on the S3's own USB
// port (GPIO 19/20), read and written through the wear-levelling handle.
// storage.c decides who has the volume; this only serves it while told to.
#ifndef USBDRIVE_H
#define USBDRIVE_H

#include <stdbool.h>
#include <stdint.h>
#include "wear_levelling.h"

// Starts TinyUSB. The drive reads as not present until usb_drive_give.
bool usb_drive_init(void);
// A host has configured the device.
bool usb_drive_host(void);
// The bus is suspended. The host keeps the volume unless the S3 needs it.
bool usb_drive_suspended(void);
// The host has the volume.
bool usb_drive_host_has(void);
// Serves wl to the host. The next command it sends gets a media change
// (UNIT ATTENTION), so it rereads everything.
void usb_drive_give(wl_handle_t wl);
// Stops serving: once this returns no host read or write is running or will
// start, and the host sees no medium.
void usb_drive_take(void);
// When the host last wrote, in esp_timer milliseconds.
uint32_t usb_drive_write_ms(void);

#endif
