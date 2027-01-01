// SPDX-License-Identifier: GPL-3.0-or-later
// Actions on the irda task for the screen (ui.c), through the same command
// queue the console uses. Any task but the irda task; send and format wait
// for the drive, so they can block for up to CONTROL_TAKE_MS.
#ifndef CONTROL_H
#define CONTROL_H

#include <stdint.h>

// Up to 10 s for the host to stop writing, and the mount.
#define CONTROL_TAKE_MS 15000

// Longest path control_send takes, with its 0: a file in a folder on the
// flash drive as the screen picks it (ui.c checks it fits).
#define CONTROL_PATH_MAX 232

typedef enum {
    CONTROL_OK,
    CONTROL_NO_DRIVE,      // the computer didn't let go of the drive
    CONTROL_NO_STORAGE,    // not mounted (not formatted)
    CONTROL_NO_FILE,
    CONTROL_NO_FLASH,      // a path on the flash drive with none mounted
    CONTROL_EMPTY,         // 0 bytes, as when the computer hasn't written it all yet
} control_result;

// Queues a send of path (under /data, or /usb on a flash drive) to the device at addr, or the first
// one found if addr is 0. On CONTROL_OK *id is the send's id: uistate's
// beam_done_id turns to it when it has ended or been refused.
control_result control_send(const char *path, uint32_t addr, uint32_t *id);
// Queues a discovery only (up to three tries while nothing answers). *id
// is its id: uistate's found_id turns to it with the devices found.
void control_discover(uint32_t *id);
// Stops the send with that id, if it's still under way.
void control_cancel(uint32_t id);
// Hangs up the call on the dial-up line.
void control_hang_up(void);
// Formats the storage partition, erasing it. The result comes as an event.
control_result control_format(void);
// The IR speed cap set with the console's irspeed, 9600 to 115200 bps.
uint32_t control_ir_speed(void);

#endif
