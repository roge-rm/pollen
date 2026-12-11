// SPDX-License-Identifier: GPL-3.0-or-later
// A byte ring for one producer task and one consumer task, with no locks.
// Only the producer calls bytering_put and bytering_head; only the consumer
// calls the rest. Pure C with GCC atomics, so it's tested on the host too.
#ifndef BYTERING_H
#define BYTERING_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct {
    uint8_t *buf;
    uint32_t size;      // a power of two
    uint32_t head;      // bytes ever written, producer's
    uint32_t tail;      // bytes ever read, consumer's
} bytering;

// size must be a power of two.
void bytering_init(bytering *r, uint8_t *buf, uint32_t size);

// Producer: all n bytes or none. False if they don't fit.
bool bytering_put(bytering *r, const uint8_t *data, size_t n);
// Producer: the write position, for bytering_skip_to.
uint32_t bytering_head(const bytering *r);
// Producer: bytes that would fit now.
size_t bytering_room(const bytering *r);

// Consumer: bytes waiting.
size_t bytering_used(const bytering *r);
// Consumer: the waiting bytes that sit in one piece from the read position.
size_t bytering_peek(const bytering *r, const uint8_t **data);
void bytering_consume(bytering *r, size_t n);
// Consumer: throws away everything written before pos, a bytering_head
// value. Does nothing if the read position is already past it.
void bytering_skip_to(bytering *r, uint32_t pos);

#endif
