// SPDX-License-Identifier: GPL-3.0-or-later
// See owner.h.
#include "owner.h"

owner_action owner_decide(const owner_in *in)
{
    if (!in->host_has) {
        if (in->host && !in->suspended && in->users == 0 && !in->busy
            && (uint32_t)(in->now_ms - in->released_ms) >= OWNER_HANDBACK_MS) {
            return OWNER_GIVE;
        }
        return OWNER_STAY;
    }
    if (!in->host) {
        return OWNER_TAKE_GONE;
    }
    if (in->users == 0) {
        return OWNER_STAY;
    }
    // A suspended host isn't writing, so there's nothing to wait for.
    if (in->suspended) {
        return OWNER_TAKE;
    }
    if ((uint32_t)(in->now_ms - in->write_ms) >= OWNER_QUIET_MS) {
        return OWNER_TAKE;
    }
    if ((uint32_t)(in->now_ms - in->wanted_ms) >= OWNER_TAKE_MAX_MS) {
        return OWNER_TAKE_LATE;
    }
    return OWNER_STAY;
}
