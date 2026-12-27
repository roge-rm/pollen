// SPDX-License-Identifier: GPL-3.0-or-later
// The IR host link on Wi-Fi (docs/ir-host.md, Connecting): the IR key, the
// certificate fingerprint as text, the KEY-first gate and the wrong-key
// limiter. Plain C with no ESP-IDF calls, so it runs in the host tests;
// irtcp.c uses it.
//
// Threading: each gate and limiter is used by one task at a time.
#ifndef IRKEY_H
#define IRKEY_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define IRK_KEY_LEN 8
// Digits and capitals without 0, 1, I, L and O: 31 characters, so a key
// is about 39.6 bits.
#define IRK_ALPHABET "23456789ABCDEFGHJKMNPQRSTUVWXYZ"
#define IRK_ALPHABET_LEN 31

// SHA-256 of the DER certificate as 32 hex pairs, capitals, with colons
// between them, as openssl x509 -fingerprint -sha256 prints it.
#define IRK_FP_TEXT (32 * 3)
// The same in 4 lines of 4 groups of 4 hex digits, for the screen.
#define IRK_FP_LINE (4 * 5)

// A new key from random bytes. rnd fills buf with n random bytes; the
// pick is unbiased.
void irk_make_key(char out[IRK_KEY_LEN + 1], void (*rnd)(void *buf, size_t n));
// 8 characters, all from the alphabet.
bool irk_key_valid(const char *key);
// The host's key matches: same length, letters in either case. Takes the
// same time wherever they differ.
bool irk_key_match(const char *key, const uint8_t *got, size_t n);

void irk_fp_text(const uint8_t sha[32], char out[IRK_FP_TEXT]);
void irk_fp_lines(const uint8_t sha[32], char out[4][IRK_FP_LINE]);

// --- The KEY-first gate. The first message inside TLS must be KEY with
// the IR key. ---

typedef enum {
    IRK_GATE_MORE,      // not decided yet, send more
    IRK_GATE_OK,        // the right key: reply KEY_OK, the rest is the session's
    IRK_GATE_WRONG,     // a KEY with the wrong key
    IRK_GATE_NOT_KEY,   // anything else first, or a bad KEY
} irk_gate_result;

typedef struct {
    uint8_t hdr[4];
    uint8_t hn;
    uint16_t len, got;
    uint8_t payload[256];
    uint8_t about;          // the type ERR names, 0 for a bad start byte
    irk_gate_result result;
} irk_gate;

void irk_gate_init(irk_gate *g);
// Bytes from the host. *used is how many it took; on IRK_GATE_OK the bytes
// after those go to the session. Once decided it takes nothing more.
irk_gate_result irk_gate_feed(irk_gate *g, const char *key, const uint8_t *d, size_t n,
                              size_t *used);
// The reply to a decided gate: KEY_OK, or ERR 1 (bad message) about KEY
// ("wrong key") or about the type sent first ("KEY first"). The length, or
// 0 if it doesn't fit or the gate is undecided.
size_t irk_gate_reply(const irk_gate *g, uint8_t *out, size_t cap);
// The ERR for no KEY in time.
size_t irk_gate_timeout_reply(uint8_t *out, size_t cap);

// --- Wrong-key limit, by address: 5 failed tries within a minute lock the
// address out for a minute. A right key clears its count. With every slot
// locked, an address not in the table is locked too. ---

#define IRK_LIMIT_SLOTS 16
#define IRK_LIMIT_TRIES 5
#define IRK_LIMIT_US 60000000ull

typedef struct {
    bool used;
    uint32_t addr;
    uint8_t fails;
    uint64_t first_us;      // the first of fails
    uint64_t until_us;      // locked until, 0 if not
} irk_limit_entry;

typedef struct {
    irk_limit_entry e[IRK_LIMIT_SLOTS];
} irk_limiter;

void irk_limit_init(irk_limiter *l);
// The address may try now.
bool irk_limit_allowed(irk_limiter *l, uint32_t addr, uint64_t now_us);
// A failed try. True if it locked the address.
bool irk_limit_fail(irk_limiter *l, uint32_t addr, uint64_t now_us);
void irk_limit_ok(irk_limiter *l, uint32_t addr);

#endif
