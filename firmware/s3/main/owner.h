// SPDX-License-Identifier: GPL-3.0-or-later
// Who has the storage volume, the S3 or a USB host: the decision only, with
// no hardware, so it can be tested on the host. storage.c acts on it.
#ifndef OWNER_H
#define OWNER_H

#include <stdbool.h>
#include <stdint.h>

// After the last S3 hold is released, wait this long before handing the
// volume to the host, so back-to-back beams don't make the drive come and go.
#define OWNER_HANDBACK_MS 1000
// Taking it back waits for the host to stop writing for this long...
#define OWNER_QUIET_MS    1000
// ...but no longer than this after the S3 asked.
#define OWNER_TAKE_MAX_MS 10000

typedef enum {
    OWNER_STAY,         // nothing to do
    OWNER_GIVE,         // hand the volume to the host
    OWNER_TAKE,         // take it back, the host has been quiet
    OWNER_TAKE_LATE,    // take it back, the host kept writing
    OWNER_TAKE_GONE,    // take it back, the host went away
} owner_action;

typedef struct {
    bool host_has;          // the host has the volume now
    bool host;              // a host is attached (configured)
    bool suspended;         // ...but the bus is suspended
    int users;              // S3 holds (storage_acquire)
    bool busy;              // the S3 can't let go yet (a file still open)
    uint32_t now_ms;
    uint32_t released_ms;   // last storage_release
    uint32_t wanted_ms;     // when users last went from 0 to 1
    uint32_t write_ms;      // the host's last write
} owner_in;

// Times are a free-running millisecond count; differences wrap safely.
owner_action owner_decide(const owner_in *in);

#endif
