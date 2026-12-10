// SPDX-License-Identifier: GPL-3.0-or-later
// Volume ownership decisions from firmware/s3/main/owner.c.
#include "check.h"
#include "owner.h"

// The S3 has it, a host is attached, nothing held, released long ago.
static owner_in s3_idle(void)
{
    owner_in in = {.host_has = false, .host = true, .users = 0, .busy = false,
                   .now_ms = 50000, .released_ms = 1000, .wanted_ms = 0, .write_ms = 0};
    return in;
}

static void test_give(void)
{
    owner_in in = s3_idle();
    CHECK_EQ(owner_decide(&in), OWNER_GIVE);
    in.host = false;
    CHECK_EQ(owner_decide(&in), OWNER_STAY);
    in = s3_idle();
    in.users = 1;
    CHECK_EQ(owner_decide(&in), OWNER_STAY);
    in = s3_idle();
    in.busy = true;
    CHECK_EQ(owner_decide(&in), OWNER_STAY);
    // Not until a second after the last release.
    in = s3_idle();
    in.released_ms = in.now_ms - 999;
    CHECK_EQ(owner_decide(&in), OWNER_STAY);
    in.released_ms = in.now_ms - 1000;
    CHECK_EQ(owner_decide(&in), OWNER_GIVE);
    // Across the counter wrapping.
    in.now_ms = 200;
    in.released_ms = 0xffffff00u;
    CHECK_EQ(owner_decide(&in), OWNER_STAY);
    in.now_ms = 1000;
    CHECK_EQ(owner_decide(&in), OWNER_GIVE);
}

static void test_take(void)
{
    owner_in in = s3_idle();
    in.host_has = true;
    CHECK_EQ(owner_decide(&in), OWNER_STAY);
    in.host = false;
    CHECK_EQ(owner_decide(&in), OWNER_TAKE_GONE);
    in.host = true;
    in.users = 1;
    in.wanted_ms = in.now_ms;
    // The host wrote half a second ago: wait.
    in.write_ms = in.now_ms - 500;
    CHECK_EQ(owner_decide(&in), OWNER_STAY);
    in.write_ms = in.now_ms - 1000;
    CHECK_EQ(owner_decide(&in), OWNER_TAKE);
    // Still writing ten seconds after the S3 asked: take it anyway.
    in.write_ms = in.now_ms - 10;
    in.wanted_ms = in.now_ms - 9999;
    CHECK_EQ(owner_decide(&in), OWNER_STAY);
    in.wanted_ms = in.now_ms - 10000;
    CHECK_EQ(owner_decide(&in), OWNER_TAKE_LATE);
    // A host that goes away is never waited for.
    in.host = false;
    CHECK_EQ(owner_decide(&in), OWNER_TAKE_GONE);
}

static void test_suspend(void)
{
    // A suspended host keeps the drive while the S3 doesn't need it.
    owner_in in = s3_idle();
    in.host_has = true;
    in.suspended = true;
    CHECK_EQ(owner_decide(&in), OWNER_STAY);
    // It isn't given the drive while suspended.
    in = s3_idle();
    in.suspended = true;
    CHECK_EQ(owner_decide(&in), OWNER_STAY);
    // When the S3 needs it, suspended counts as idle, even mid-write.
    in = s3_idle();
    in.host_has = true;
    in.suspended = true;
    in.users = 1;
    in.wanted_ms = in.now_ms;
    in.write_ms = in.now_ms - 10;
    CHECK_EQ(owner_decide(&in), OWNER_TAKE);
    // A real detach is still immediate.
    in.host = false;
    CHECK_EQ(owner_decide(&in), OWNER_TAKE_GONE);
}

void test_owner(void)
{
    test_give();
    test_take();
    test_suspend();
}
