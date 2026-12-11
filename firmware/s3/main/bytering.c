// SPDX-License-Identifier: GPL-3.0-or-later
// See bytering.h. head and tail run free and wrap at 2^32; the producer
// publishes head with release after copying, the consumer tail after reading.
#include "bytering.h"
#include <string.h>

void bytering_init(bytering *r, uint8_t *buf, uint32_t size)
{
    r->buf = buf;
    r->size = size;
    r->head = 0;
    r->tail = 0;
}

bool bytering_put(bytering *r, const uint8_t *data, size_t n)
{
    uint32_t head = r->head;
    uint32_t tail = __atomic_load_n(&r->tail, __ATOMIC_ACQUIRE);
    if (n > r->size - (head - tail)) {
        return false;
    }
    uint32_t at = head & (r->size - 1);
    size_t first = r->size - at < n ? r->size - at : n;
    memcpy(r->buf + at, data, first);
    memcpy(r->buf, data + first, n - first);
    __atomic_store_n(&r->head, head + (uint32_t)n, __ATOMIC_RELEASE);
    return true;
}

uint32_t bytering_head(const bytering *r)
{
    return r->head;
}

size_t bytering_room(const bytering *r)
{
    return r->size - (r->head - __atomic_load_n(&r->tail, __ATOMIC_ACQUIRE));
}

size_t bytering_used(const bytering *r)
{
    return __atomic_load_n(&r->head, __ATOMIC_ACQUIRE) - r->tail;
}

size_t bytering_peek(const bytering *r, const uint8_t **data)
{
    size_t used = bytering_used(r);
    uint32_t at = r->tail & (r->size - 1);
    *data = r->buf + at;
    return r->size - at < used ? r->size - at : used;
}

void bytering_consume(bytering *r, size_t n)
{
    __atomic_store_n(&r->tail, r->tail + (uint32_t)n, __ATOMIC_RELEASE);
}

void bytering_skip_to(bytering *r, uint32_t pos)
{
    if ((int32_t)(pos - r->tail) > 0) {
        __atomic_store_n(&r->tail, pos, __ATOMIC_RELEASE);
    }
}
