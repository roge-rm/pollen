// SPDX-License-Identifier: GPL-3.0-or-later
// See tlspsk.h. Nothing here logs or keeps keys, tickets or payload.
//
// The handshake reaches into mbedTLS's own handshake state (ssl_misc.h, as
// ESP-IDF's dynamic buffer code does) to send more than one ticket after a
// resumption, so it's tied to mbedTLS 3.6.
#define MBEDTLS_ALLOW_PRIVATE_ACCESS
#include "tlspsk.h"
#include <string.h>
#include "ssl_misc.h"
#include "mbedtls/constant_time.h"
#include "mbedtls/md.h"
#include "mbedtls/platform_util.h"
#include "mbedtls/ssl_ticket.h"

#if MBEDTLS_VERSION_MAJOR != 3 || MBEDTLS_VERSION_MINOR != 6
#error "tlspsk_handshake relies on mbedTLS 3.6 internals"
#endif

#define TAG_LEN 16
#define BIND_LEN 32
#define KEY_NAME_LEN 4      // mbedTLS's ticket key name
#define KEY_BYTES 32        // ChaCha20

static mbedtls_ssl_ticket_context tickets;
static uint8_t bind_key[BIND_LEN];
static unsigned gen;    // bumped by tlspsk_tickets_reset, under the lock
static tlspsk_rng rng_fn;
static void *rng_p;
static tlspsk_lookup lookup_fn;
static void (*lock_fn)(void);
static void (*unlock_fn)(void);

static const int suites[] = {MBEDTLS_TLS1_3_CHACHA20_POLY1305_SHA256, 0};
static const uint16_t groups[] = {MBEDTLS_SSL_IANA_TLS_GROUP_X25519, MBEDTLS_SSL_IANA_TLS_GROUP_NONE};

static void lock(void)
{
    if (lock_fn) {
        lock_fn();
    }
}

static void unlock(void)
{
    if (unlock_fn) {
        unlock_fn();
    }
}

// HMAC-SHA256 of name and ticket under bind_key, cut to TAG_LEN.
static int ticket_tag(const uint8_t *name, size_t name_len, const uint8_t *t, size_t t_len,
                      uint8_t tag[TAG_LEN])
{
    mbedtls_md_context_t md;
    uint8_t full[32];
    mbedtls_md_init(&md);
    int r = mbedtls_md_setup(&md, mbedtls_md_info_from_type(MBEDTLS_MD_SHA256), 1);
    if (!r) {
        r = mbedtls_md_hmac_starts(&md, bind_key, sizeof(bind_key));
    }
    uint8_t n = (uint8_t)name_len;
    if (!r) {
        r = mbedtls_md_hmac_update(&md, &n, 1);
    }
    if (!r) {
        r = mbedtls_md_hmac_update(&md, name, name_len);
    }
    if (!r) {
        r = mbedtls_md_hmac_update(&md, t, t_len);
    }
    if (!r) {
        r = mbedtls_md_hmac_finish(&md, full);
    }
    mbedtls_md_free(&md);
    memcpy(tag, full, TAG_LEN);
    mbedtls_platform_zeroize(full, sizeof(full));
    return r;
}

// Our ticket: name length, name, tag, then mbedTLS's ticket.
static int ticket_write(void *p, const mbedtls_ssl_session *session, unsigned char *start,
                        const unsigned char *end, size_t *tlen, uint32_t *lifetime)
{
    tlspsk_peer *peer = p;
    size_t n = strlen(peer->device);
    size_t head = 1 + n + TAG_LEN;
    if (!n || end < start || (size_t)(end - start) < head) {
        return MBEDTLS_ERR_SSL_BUFFER_TOO_SMALL;
    }
    size_t inner = 0;
    lock();
    // A device removed, renamed or paired since its key or ticket was
    // looked up; its name may belong to someone else now.
    int r = 0;
    if (peer->gen != gen) {
        peer->keys_changed = true;
        r = MBEDTLS_ERR_SSL_SESSION_TICKET_EXPIRED;
    }
    if (!r) {
        r = mbedtls_ssl_ticket_write(&tickets, session, start + head, end, &inner, lifetime);
    }
    if (!r) {
        start[0] = (uint8_t)n;
        memcpy(start + 1, peer->device, n);
        r = ticket_tag(start + 1, n, start + head, inner, start + 1 + n);
    }
    unlock();
    if (r) {
        return r;
    }
    *tlen = head + inner;
    peer->tickets++;
    return 0;
}

static int ticket_parse(void *p, mbedtls_ssl_session *session, unsigned char *buf, size_t len)
{
    tlspsk_peer *peer = p;
    if (len < 1) {
        return MBEDTLS_ERR_SSL_INVALID_MAC;
    }
    size_t n = buf[0];
    size_t head = 1 + n + TAG_LEN;
    char name[PAIR_ID_MAX + 1];
    if (n < 1 || n > PAIR_ID_MAX || len <= head) {
        return MBEDTLS_ERR_SSL_INVALID_MAC;
    }
    memcpy(name, buf + 1, n);
    name[n] = 0;
    if (!pairlist_name_ok(name)) {
        return MBEDTLS_ERR_SSL_INVALID_MAC;
    }
    uint8_t tag[TAG_LEN];
    lock();
    unsigned g = gen;
    int r = ticket_tag(buf + 1, n, buf + head, len - head, tag);
    if (!r && mbedtls_ct_memcmp(tag, buf + 1 + n, TAG_LEN) != 0) {
        r = MBEDTLS_ERR_SSL_INVALID_MAC;
    }
    if (!r) {
        r = mbedtls_ssl_ticket_parse(&tickets, session, buf + head, len - head);
    }
    unlock();
    // A good ticket for a device that's gone.
    if (!r && !lookup_fn((const uint8_t *)name, n, NULL)) {
        r = MBEDTLS_ERR_SSL_INVALID_MAC;
    }
    if (r) {
        // The name came in the clear and was well formed; worth a log line.
        memcpy(peer->offered, name, n + 1);
        peer->stale = true;
        return r;
    }
    // Resumption in psk_ke or psk_dhe_ke, whatever the first handshake
    // offered.
    session->ticket_flags |= MBEDTLS_SSL_TLS1_3_TICKET_ALLOW_PSK_RESUMPTION |
                             MBEDTLS_SSL_TLS1_3_TICKET_ALLOW_PSK_EPHEMERAL_RESUMPTION;
    // mbedTLS may still turn it down on age and go on to the next identity;
    // tlspsk_handshake takes it as the device only if it resumes. Parsing
    // stops at the identity it picks, so that's the last one here.
    memcpy(peer->ticket_dev, name, n + 1);
    peer->ticket_gen = g;
    peer->stale = false;
    return 0;
}

// An external PSK by its identity, a paired device name.
static int psk_lookup(void *p, mbedtls_ssl_context *ssl, const unsigned char *id, size_t len)
{
    tlspsk_peer *peer = p;
    uint8_t key[PAIR_KEY_LEN];
    // The generation before the key, so a reset in between is caught.
    lock();
    unsigned g = gen;
    unlock();
    if (len >= 1 && len <= PAIR_ID_MAX && lookup_fn(id, len, key)) {
        int r = mbedtls_ssl_set_hs_psk(ssl, key, sizeof(key));
        mbedtls_platform_zeroize(key, sizeof(key));
        if (r) {
            return r;
        }
        memcpy(peer->device, id, len);
        peer->device[len] = 0;
        peer->known = true;
        peer->gen = g;
        return 0;
    }
    // Our own tickets come here too when they didn't parse; that's logged
    // by name already.
    if (!peer->stale) {
        pairlist_sanitise(id, len, peer->offered, sizeof(peer->offered));
    }
    return -1;
}

static int new_keys(void)
{
    // The bind key first: alone it stops every old ticket, even if a
    // rotate below fails. Then both of mbedTLS's ticket keys.
    uint8_t name[KEY_NAME_LEN], key[KEY_BYTES];
    gen++;
    int r = rng_fn(rng_p, bind_key, sizeof(bind_key));
    for (int i = 0; i < 2 && !r; i++) {
        r = rng_fn(rng_p, name, sizeof(name));
        if (!r) {
            r = rng_fn(rng_p, key, sizeof(key));
        }
        if (!r) {
            r = mbedtls_ssl_ticket_rotate(&tickets, name, sizeof(name), key, sizeof(key), TLSPSK_TICKET_LIFE);
        }
    }
    mbedtls_platform_zeroize(key, sizeof(key));
    return r;
}

int tlspsk_init(tlspsk_rng rng, void *p_rng, tlspsk_lookup lookup, void (*lk)(void), void (*unlk)(void))
{
    rng_fn = rng;
    rng_p = p_rng;
    lookup_fn = lookup;
    lock_fn = lk;
    unlock_fn = unlk;
    mbedtls_ssl_ticket_init(&tickets);
    int r = mbedtls_ssl_ticket_setup(&tickets, rng, p_rng, MBEDTLS_CIPHER_CHACHA20_POLY1305, TLSPSK_TICKET_LIFE);
    if (!r) {
        r = rng(p_rng, bind_key, sizeof(bind_key));
    }
    return r;
}

int tlspsk_tickets_reset(void)
{
    lock();
    int r = new_keys();
    unlock();
    return r;
}

int tlspsk_conf(mbedtls_ssl_config *conf, tlspsk_peer *peer, tlspsk_rng rng, void *p_rng)
{
    int r = mbedtls_ssl_config_defaults(conf, MBEDTLS_SSL_IS_SERVER, MBEDTLS_SSL_TRANSPORT_STREAM,
                                        MBEDTLS_SSL_PRESET_DEFAULT);
    if (r) {
        return r;
    }
    mbedtls_ssl_conf_rng(conf, rng, p_rng);
    mbedtls_ssl_conf_min_tls_version(conf, MBEDTLS_SSL_VERSION_TLS1_3);
    mbedtls_ssl_conf_max_tls_version(conf, MBEDTLS_SSL_VERSION_TLS1_3);
    mbedtls_ssl_conf_ciphersuites(conf, suites);
    mbedtls_ssl_conf_groups(conf, groups);
    mbedtls_ssl_conf_tls13_key_exchange_modes(conf, MBEDTLS_SSL_TLS1_3_KEY_EXCHANGE_MODE_PSK_ALL);
    mbedtls_ssl_conf_psk_cb(conf, psk_lookup, peer);
    mbedtls_ssl_conf_session_tickets_cb(conf, ticket_write, ticket_parse, peer);
    mbedtls_ssl_conf_new_session_tickets(conf, TLSPSK_TICKETS);
    return 0;
}

int tlspsk_handshake(mbedtls_ssl_context *ssl, tlspsk_peer *peer)
{
    // ESP-IDF's dynamic buffer option replaces mbedtls_ssl_setup with its
    // own handshake init, which leaves the ticket count at 0, so no tickets
    // go out. Set it from the config before the ClientHello is read.
    if (ssl->handshake && ssl->state <= MBEDTLS_SSL_CLIENT_HELLO) {
        ssl->handshake->new_session_tickets_count = ssl->conf->new_session_tickets_count;
    }
    while (ssl->state != MBEDTLS_SSL_HANDSHAKE_OVER) {
        // mbedTLS sets resume once it has picked a ticket; that ticket's
        // device is the peer.
        if (ssl->handshake && ssl->handshake->resume && !peer->resumed) {
            memcpy(peer->device, peer->ticket_dev, sizeof(peer->device));
            peer->gen = peer->ticket_gen;
            peer->resumed = true;
        }
        // After a resumption mbedTLS sends one ticket only. Treated as a
        // full handshake from here on, it sends new_session_tickets.
        if (ssl->state == MBEDTLS_SSL_TLS1_3_NEW_SESSION_TICKET && ssl->handshake &&
            ssl->handshake->resume && !peer->more_tickets) {
            ssl->handshake->resume = 0;
            peer->more_tickets = true;
        }
        int r = mbedtls_ssl_handshake_step(ssl);
        if (r) {
            return r;
        }
    }
    return 0;
}
