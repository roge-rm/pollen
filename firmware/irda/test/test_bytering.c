// SPDX-License-Identifier: GPL-3.0-or-later
// The PPP output ring from firmware/s3/main/bytering.c.
#include <string.h>
#include "check.h"
#include "bytering.h"

static void take_all(bytering *r, uint8_t *out, size_t max, size_t *got)
{
    *got = 0;
    for (;;) {
        const uint8_t *p;
        size_t n = bytering_peek(r, &p);
        if (!n || *got + n > max) {
            break;
        }
        memcpy(out + *got, p, n);
        *got += n;
        bytering_consume(r, n);
    }
}

void test_bytering(void)
{
    static uint8_t mem[16];
    bytering r;
    bytering_init(&r, mem, sizeof(mem));
    CHECK_EQ(bytering_used(&r), 0);
    const uint8_t *p;
    CHECK_EQ(bytering_peek(&r, &p), 0);

    // All or nothing.
    uint8_t data[20];
    for (int i = 0; i < 20; i++) {
        data[i] = (uint8_t)(i + 1);
    }
    CHECK_EQ(bytering_room(&r), 16);
    CHECK(bytering_put(&r, data, 10));
    CHECK(!bytering_put(&r, data, 7));
    CHECK_EQ(bytering_used(&r), 10);
    CHECK_EQ(bytering_room(&r), 6);
    CHECK(bytering_put(&r, data + 10, 6));
    CHECK_EQ(bytering_used(&r), 16);
    CHECK_EQ(bytering_room(&r), 0);
    CHECK(!bytering_put(&r, data, 1));
    CHECK(bytering_put(&r, data, 0));

    uint8_t out[32];
    size_t got;
    take_all(&r, out, sizeof(out), &got);
    CHECK_EQ(got, 16);
    CHECK(memcmp(out, data, 16) == 0);
    CHECK_EQ(bytering_used(&r), 0);

    // A put across the end comes out in two pieces, in order.
    CHECK(bytering_put(&r, data, 10));
    take_all(&r, out, sizeof(out), &got);
    CHECK_EQ(got, 10);
    CHECK(bytering_put(&r, data, 12));   // 6 to the end, 6 from the start
    CHECK(!bytering_put(&r, data, 5));
    size_t first = bytering_peek(&r, &p);
    CHECK_EQ(first, 6);
    take_all(&r, out, sizeof(out), &got);
    CHECK_EQ(got, 12);
    CHECK(memcmp(out, data, 12) == 0);

    // Skipping old bytes: everything before the mark goes, later bytes stay.
    CHECK(bytering_put(&r, data, 4));
    uint32_t mark = bytering_head(&r);
    CHECK(bytering_put(&r, data + 4, 3));
    bytering_skip_to(&r, mark);
    CHECK_EQ(bytering_used(&r), 3);
    take_all(&r, out, sizeof(out), &got);
    CHECK_EQ(got, 3);
    CHECK(memcmp(out, data + 4, 3) == 0);
    // An old mark doesn't move the read position back.
    CHECK(bytering_put(&r, data, 2));
    bytering_skip_to(&r, mark);
    CHECK_EQ(bytering_used(&r), 2);

    // Positions wrap at 2^32.
    bytering_init(&r, mem, sizeof(mem));
    r.head = r.tail = 0xfffffffau;
    CHECK(bytering_put(&r, data, 12));
    CHECK_EQ(bytering_used(&r), 12);
    mark = bytering_head(&r);
    CHECK_EQ(mark, 6);
    CHECK(bytering_put(&r, data, 3));
    bytering_skip_to(&r, mark);
    CHECK_EQ(bytering_used(&r), 3);
    take_all(&r, out, sizeof(out), &got);
    CHECK_EQ(got, 3);
    CHECK(memcmp(out, data, 3) == 0);
}
