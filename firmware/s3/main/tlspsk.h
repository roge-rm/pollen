// SPDX-License-Identifier: GPL-3.0-or-later
// The mbedTLS side of the secure IR link on port 4444 (tls.c): a TLS 1.3
// server with external PSKs from pairing and session tickets. Only mbedTLS
// here, no ESP-IDF, so a host test can run it against a client.
//
// TLS 1.3 only, TLS_CHACHA20_POLY1305_SHA256, X25519, psk_ke or psk_dhe_ke
// as the client offers. No certificates, no early data.
//
// Tickets: TLSPSK_TICKETS after every full handshake and every resumption,
// each good for 7 days. Each ticket carries the name of the device it was
// made for, bound to it with an HMAC, and only resumes while that device is
// still paired. The ticket keys live in RAM, mbedTLS rotates them every
// 7 days, and tlspsk_tickets_reset replaces them outright.
//
// Threading: tlspsk_init first, then any task. The ticket keys are behind
// the lock passed to tlspsk_init.
#ifndef TLSPSK_H
#define TLSPSK_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "mbedtls/ssl.h"
#include "pairlist.h"

#define TLSPSK_TICKETS 2
#define TLSPSK_TICKET_LIFE 604800   // seconds, the TLS 1.3 limit
#define TLSPSK_RECORD_MAX 2000      // plaintext bytes per record we write

typedef int (*tlspsk_rng)(void *p, unsigned char *buf, size_t len);
// The key for a paired name, or false. key may be NULL to only ask whether
// it's paired.
typedef bool (*tlspsk_lookup)(const uint8_t *id, size_t len, uint8_t key[PAIR_KEY_LEN]);

// Sets up the ticket keys. lock and unlock may be NULL with one thread.
int tlspsk_init(tlspsk_rng rng, void *p_rng, tlspsk_lookup lookup, void (*lock)(void),
                void (*unlock)(void));
// New ticket keys; every ticket out there stops working, and handshakes in
// flight that looked up a key before this send no tickets and fail.
int tlspsk_tickets_reset(void);

// What one session learnt about its peer. Names here are safe to log.
typedef struct {
    char device[PAIR_ID_MAX + 1];   // the paired device, once known
    char offered[24];               // the last name offered that isn't paired
    char ticket_dev[PAIR_ID_MAX + 1];   // the last ticket that parsed
    bool known;                     // a paired name was offered, its key set
    bool resumed;                   // mbedTLS resumed from ticket_dev's ticket
    bool stale;                     // a ticket for offered that no longer works
    bool keys_changed;              // the ticket keys changed mid-handshake
    int tickets;                    // tickets sent
    bool more_tickets;              // the fix for resumptions was applied
    unsigned gen, ticket_gen;       // ticket key generation at lookup, parse
} tlspsk_peer;

// Server config for one session; peer must outlive it.
int tlspsk_conf(mbedtls_ssl_config *conf, tlspsk_peer *peer, tlspsk_rng rng, void *p_rng);

// mbedtls_ssl_handshake for these sessions, called again on WANT_READ or
// WANT_WRITE. mbedTLS sends one ticket after a resumption; this makes it
// TLSPSK_TICKETS.
int tlspsk_handshake(mbedtls_ssl_context *ssl, tlspsk_peer *peer);

#endif
