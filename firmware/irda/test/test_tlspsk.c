// SPDX-License-Identifier: GPL-3.0-or-later
// The secure IR link's TLS 1.3 server (firmware/s3/main/tlspsk.c) against an
// mbedTLS client over memory pipes, both from ESP-IDF's mbedTLS 3.6: full
// handshakes, tickets after full handshakes and resumptions, psk_ke
// resumption from a psk_dhe_ke handshake and the other way, tickets turned
// down on age or damage falling back to the key, bad keys, unknown names,
// dropped tickets and key changes mid-handshake.
#define MBEDTLS_ALLOW_PRIVATE_ACCESS
#include <stdio.h>
#include <string.h>
#include "check.h"
#include "mbedtls/ctr_drbg.h"
#include "mbedtls/entropy.h"
#include "mbedtls/ssl.h"
#include "psa/crypto.h"
#include "tlspsk.h"

int check_failures;
int check_count;

static mbedtls_entropy_context entropy;
static mbedtls_ctr_drbg_context drbg;
static pair_list paired;

static const uint8_t key1[PAIR_KEY_LEN] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16};
static const uint8_t key2[PAIR_KEY_LEN] = {9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9};

static bool lookup(const uint8_t *id, size_t len, uint8_t key[PAIR_KEY_LEN])
{
    int i = pairlist_find(&paired, id, len);
    if (i >= 0 && key) {
        memcpy(key, paired.dev[i].key, PAIR_KEY_LEN);
    }
    return i >= 0;
}

typedef struct {
    uint8_t buf[1 << 16];
    size_t len;
} pipe_t;

typedef struct {
    pipe_t *in, *out;
} ends;

static int p_send(void *ctx, const unsigned char *b, size_t n)
{
    pipe_t *p = ((ends *)ctx)->out;
    if (n > sizeof(p->buf) - p->len) {
        n = sizeof(p->buf) - p->len;
    }
    if (!n) {
        return MBEDTLS_ERR_SSL_WANT_WRITE;
    }
    memcpy(p->buf + p->len, b, n);
    p->len += n;
    return (int)n;
}

static int p_recv(void *ctx, unsigned char *b, size_t n)
{
    pipe_t *p = ((ends *)ctx)->in;
    if (!p->len) {
        return MBEDTLS_ERR_SSL_WANT_READ;
    }
    if (n > p->len) {
        n = p->len;
    }
    memcpy(b, p->buf, n);
    memmove(p->buf, p->buf + n, p->len - n);
    p->len -= n;
    return (int)n;
}

static const int suites[] = {MBEDTLS_TLS1_3_CHACHA20_POLY1305_SHA256, 0};
static const uint16_t groups[] = {MBEDTLS_SSL_IANA_TLS_GROUP_X25519, MBEDTLS_SSL_IANA_TLS_GROUP_NONE};

typedef struct {
    // What to offer.
    const char *id;                 // an external PSK, or NULL
    const uint8_t *key;
    int modes;                      // psk_key_exchange_modes
    const mbedtls_ssl_session *ticket;  // to resume, or NULL
    bool reset_mid;                 // new ticket keys once the server has a key
    // What happened.
    int srv_ret, cli_ret;
    tlspsk_peer peer;
    int tickets_got;
    mbedtls_ssl_session saved;      // the client's last ticket
    bool have_saved;
    char echoed[64];
} run_t;

// One connection: handshake, the client takes its tickets, one line each way.
static void run(run_t *r)
{
    static pipe_t c2s, s2c;
    c2s.len = s2c.len = 0;
    ends srv_ends = {&c2s, &s2c}, cli_ends = {&s2c, &c2s};
    mbedtls_ssl_context srv, cli;
    mbedtls_ssl_config scf, ccf;
    mbedtls_ssl_init(&srv);
    mbedtls_ssl_init(&cli);
    mbedtls_ssl_config_init(&scf);
    mbedtls_ssl_config_init(&ccf);
    memset(&r->peer, 0, sizeof(r->peer));
    mbedtls_ssl_session_init(&r->saved);
    r->have_saved = false;
    r->tickets_got = 0;
    r->echoed[0] = 0;

    CHECK_EQ(tlspsk_conf(&scf, &r->peer, mbedtls_ctr_drbg_random, &drbg), 0);
    CHECK_EQ(mbedtls_ssl_setup(&srv, &scf), 0);
    mbedtls_ssl_set_bio(&srv, &srv_ends, p_send, p_recv, NULL);

    CHECK_EQ(mbedtls_ssl_config_defaults(&ccf, MBEDTLS_SSL_IS_CLIENT, MBEDTLS_SSL_TRANSPORT_STREAM,
                                         MBEDTLS_SSL_PRESET_DEFAULT), 0);
    mbedtls_ssl_conf_rng(&ccf, mbedtls_ctr_drbg_random, &drbg);
    mbedtls_ssl_conf_min_tls_version(&ccf, MBEDTLS_SSL_VERSION_TLS1_3);
    mbedtls_ssl_conf_max_tls_version(&ccf, MBEDTLS_SSL_VERSION_TLS1_3);
    mbedtls_ssl_conf_ciphersuites(&ccf, suites);
    mbedtls_ssl_conf_groups(&ccf, groups);
    mbedtls_ssl_conf_tls13_key_exchange_modes(&ccf, r->modes);
    mbedtls_ssl_conf_session_tickets(&ccf, MBEDTLS_SSL_SESSION_TICKETS_ENABLED);
    mbedtls_ssl_conf_tls13_enable_signal_new_session_tickets(&ccf, MBEDTLS_SSL_TLS1_3_SIGNAL_NEW_SESSION_TICKETS_ENABLED);
    if (r->id) {
        CHECK_EQ(mbedtls_ssl_conf_psk(&ccf, r->key, PAIR_KEY_LEN, (const unsigned char *)r->id,
                                      strlen(r->id)), 0);
    }
    CHECK_EQ(mbedtls_ssl_setup(&cli, &ccf), 0);
    mbedtls_ssl_set_bio(&cli, &cli_ends, p_send, p_recv, NULL);
    if (r->ticket) {
        CHECK_EQ(mbedtls_ssl_set_session(&cli, r->ticket), 0);
    }

    int sr = MBEDTLS_ERR_SSL_WANT_READ, cr = MBEDTLS_ERR_SSL_WANT_READ;
    for (int i = 0; i < 100; i++) {
        if (cr == MBEDTLS_ERR_SSL_WANT_READ || cr == MBEDTLS_ERR_SSL_WANT_WRITE) {
            cr = mbedtls_ssl_handshake(&cli);
        }
        if (sr == MBEDTLS_ERR_SSL_WANT_READ || sr == MBEDTLS_ERR_SSL_WANT_WRITE) {
            sr = tlspsk_handshake(&srv, &r->peer);
        }
        if (r->reset_mid && (r->peer.known || r->peer.ticket_dev[0])) {
            CHECK_EQ(tlspsk_tickets_reset(), 0);
            r->reset_mid = false;
        }
        bool cw = cr == MBEDTLS_ERR_SSL_WANT_READ || cr == MBEDTLS_ERR_SSL_WANT_WRITE;
        bool sw = sr == MBEDTLS_ERR_SSL_WANT_READ || sr == MBEDTLS_ERR_SSL_WANT_WRITE;
        if ((!cw && !sw) || (!sw && sr != 0) || (!cw && cr != 0 && !c2s.len && !s2c.len)) {
            break;
        }
    }
    r->srv_ret = sr;
    r->cli_ret = cr;
    if (sr == 0 && cr == 0) {
        const char hello[] = "TLS1 imap.gmail.com 993\r\n";
        unsigned char buf[256];
        CHECK_EQ(mbedtls_ssl_write(&cli, (const unsigned char *)hello, sizeof(hello) - 1), (int)sizeof(hello) - 1);
        // The client reads the tickets on its way to the server's reply.
        int n = mbedtls_ssl_read(&srv, buf, sizeof(buf));
        CHECK_EQ(n, (int)sizeof(hello) - 1);
        CHECK_EQ(mbedtls_ssl_write(&srv, (const unsigned char *)"OK\r\n", 4), 4);
        for (int i = 0; i < 10; i++) {
            n = mbedtls_ssl_read(&cli, buf, sizeof(buf) - 1);
            if (n == MBEDTLS_ERR_SSL_RECEIVED_NEW_SESSION_TICKET) {
                r->tickets_got++;
                if (r->have_saved) {
                    mbedtls_ssl_session_free(&r->saved);
                    mbedtls_ssl_session_init(&r->saved);
                }
                CHECK_EQ(mbedtls_ssl_get_session(&cli, &r->saved), 0);
                r->have_saved = true;
                continue;
            }
            // A ticket mbedTLS took without saying so, more to come.
            if (n == MBEDTLS_ERR_SSL_WANT_READ) {
                continue;
            }
            if (n > 0) {
                buf[n] = 0;
                snprintf(r->echoed, sizeof(r->echoed), "%.40s", (char *)buf);
            }
            break;
        }
    }
    mbedtls_ssl_free(&srv);
    mbedtls_ssl_free(&cli);
    mbedtls_ssl_config_free(&scf);
    mbedtls_ssl_config_free(&ccf);
}

static void free_run(run_t *r)
{
    mbedtls_ssl_session_free(&r->saved);
}

int main(void)
{
    CHECK_EQ(psa_crypto_init(), PSA_SUCCESS);
    mbedtls_entropy_init(&entropy);
    mbedtls_ctr_drbg_init(&drbg);
    CHECK_EQ(mbedtls_ctr_drbg_seed(&drbg, mbedtls_entropy_func, &entropy, NULL, 0), 0);
    CHECK_EQ(pairlist_add(&paired, "dana-1", key1), PAIR_OK);
    CHECK_EQ(pairlist_add(&paired, "office", key2), PAIR_OK);
    CHECK_EQ(tlspsk_init(mbedtls_ctr_drbg_random, &drbg, lookup, NULL, NULL), 0);

    // Full handshake, psk_dhe_ke only: two tickets.
    run_t full = {.id = "dana-1", .key = key1, .modes = MBEDTLS_SSL_TLS1_3_KEY_EXCHANGE_MODE_PSK_EPHEMERAL};
    run(&full);
    CHECK_EQ(full.srv_ret, 0);
    CHECK_EQ(full.cli_ret, 0);
    CHECK(strcmp(full.peer.device, "dana-1") == 0);
    CHECK(!full.peer.resumed);
    CHECK_EQ(full.peer.tickets, TLSPSK_TICKETS);
    CHECK_EQ(full.tickets_got, TLSPSK_TICKETS);
    CHECK(strcmp(full.echoed, "OK\r\n") == 0);
    CHECK(full.have_saved);
    CHECK_EQ(full.saved.ticket_lifetime, TLSPSK_TICKET_LIFE);

    // Full handshake in psk_ke.
    run_t plain = {.id = "office", .key = key2, .modes = MBEDTLS_SSL_TLS1_3_KEY_EXCHANGE_MODE_PSK};
    run(&plain);
    CHECK_EQ(plain.srv_ret, 0);
    CHECK(strcmp(plain.peer.device, "office") == 0);
    CHECK_EQ(plain.tickets_got, TLSPSK_TICKETS);

    // Resumed in psk_ke from a ticket made in psk_dhe_ke. The client only
    // offers psk_ke for a ticket that allows it, so its copy is widened the
    // same way the server's is.
    mbedtls_ssl_session t = full.saved;
    t.ticket_flags |= MBEDTLS_SSL_TLS1_3_TICKET_ALLOW_PSK_RESUMPTION;
    run_t res = {.modes = MBEDTLS_SSL_TLS1_3_KEY_EXCHANGE_MODE_PSK, .ticket = &t};
    run(&res);
    CHECK_EQ(res.srv_ret, 0);
    CHECK_EQ(res.cli_ret, 0);
    CHECK(res.peer.resumed);
    CHECK(strcmp(res.peer.device, "dana-1") == 0);
    CHECK_EQ(res.peer.tickets, TLSPSK_TICKETS);
    CHECK_EQ(res.tickets_got, TLSPSK_TICKETS);
    CHECK(strcmp(res.echoed, "OK\r\n") == 0);

    // A ticket from a resumption resumes too, in psk_dhe_ke.
    run_t res2 = {.modes = MBEDTLS_SSL_TLS1_3_KEY_EXCHANGE_MODE_PSK_ALL, .ticket = &res.saved};
    run(&res2);
    CHECK_EQ(res2.srv_ret, 0);
    CHECK(res2.peer.resumed);
    CHECK_EQ(res2.tickets_got, TLSPSK_TICKETS);

    // A ticket from a psk_ke handshake resumes with only psk_dhe_ke offered.
    mbedtls_ssl_session tk = plain.saved;
    tk.ticket_flags |= MBEDTLS_SSL_TLS1_3_TICKET_ALLOW_PSK_EPHEMERAL_RESUMPTION;
    run_t dhe = {.modes = MBEDTLS_SSL_TLS1_3_KEY_EXCHANGE_MODE_PSK_EPHEMERAL, .ticket = &tk};
    run(&dhe);
    CHECK_EQ(dhe.srv_ret, 0);
    CHECK(dhe.peer.resumed);
    CHECK(strcmp(dhe.peer.device, "office") == 0);
    CHECK_EQ(dhe.tickets_got, TLSPSK_TICKETS);
    free_run(&dhe);
    free_run(&plain);

    // A ticket that parses but whose age is off by 20 minutes, with the key
    // as well: a full handshake, not a resumption.
    mbedtls_ssl_session aged = res.saved;
    aged.ticket_reception_time -= 20 * 60 * 1000;
    run_t late = {.id = "dana-1", .key = key1, .modes = MBEDTLS_SSL_TLS1_3_KEY_EXCHANGE_MODE_PSK_ALL,
                  .ticket = &aged};
    run(&late);
    CHECK_EQ(late.srv_ret, 0);
    CHECK_EQ(late.cli_ret, 0);
    CHECK(!late.peer.resumed);
    CHECK(late.peer.known);
    CHECK(strcmp(late.peer.ticket_dev, "dana-1") == 0);
    CHECK(strcmp(late.peer.device, "dana-1") == 0);
    CHECK_EQ(late.tickets_got, TLSPSK_TICKETS);
    free_run(&late);

    // The same ticket alone fails, and isn't taken as a resumption.
    run_t late2 = {.modes = MBEDTLS_SSL_TLS1_3_KEY_EXCHANGE_MODE_PSK_ALL, .ticket = &aged};
    run(&late2);
    CHECK(late2.srv_ret != 0);
    CHECK(!late2.peer.resumed);
    CHECK(!late2.peer.known);
    CHECK(strcmp(late2.peer.ticket_dev, "dana-1") == 0);
    free_run(&late2);

    // A ticket for one device, the key of another: the key wins.
    run_t other = {.id = "office", .key = key2, .modes = MBEDTLS_SSL_TLS1_3_KEY_EXCHANGE_MODE_PSK_ALL,
                   .ticket = &aged};
    run(&other);
    CHECK_EQ(other.srv_ret, 0);
    CHECK(!other.peer.resumed);
    CHECK(strcmp(other.peer.device, "office") == 0);
    free_run(&other);

    // A damaged ticket with the key: a full handshake.
    mbedtls_ssl_session broken = res.saved;
    uint8_t copy[1024];
    CHECK(broken.ticket_len <= sizeof(copy));
    memcpy(copy, broken.ticket, broken.ticket_len);
    copy[broken.ticket_len - 1] ^= 1;
    broken.ticket = copy;
    run_t dam = {.id = "dana-1", .key = key1, .modes = MBEDTLS_SSL_TLS1_3_KEY_EXCHANGE_MODE_PSK_ALL,
                 .ticket = &broken};
    run(&dam);
    CHECK_EQ(dam.srv_ret, 0);
    CHECK(!dam.peer.resumed);
    CHECK(dam.peer.stale);
    CHECK(strcmp(dam.peer.device, "dana-1") == 0);
    CHECK_EQ(dam.tickets_got, TLSPSK_TICKETS);
    free_run(&dam);

    // New ticket keys while a handshake is in flight: it sends no tickets
    // and fails, by key and by ticket. Old tickets stop working.
    run_t mid2 = {.modes = MBEDTLS_SSL_TLS1_3_KEY_EXCHANGE_MODE_PSK_ALL, .ticket = &res2.saved,
                  .reset_mid = true};
    run(&mid2);
    CHECK(mid2.srv_ret != 0);
    CHECK(mid2.peer.resumed);
    CHECK(mid2.peer.keys_changed);
    free_run(&mid2);
    run_t mid = {.id = "dana-1", .key = key1, .modes = MBEDTLS_SSL_TLS1_3_KEY_EXCHANGE_MODE_PSK_ALL,
                 .reset_mid = true};
    run(&mid);
    CHECK(mid.srv_ret != 0);
    CHECK(mid.peer.keys_changed);
    CHECK_EQ(mid.peer.tickets, 0);
    free_run(&mid);
    run_t after = {.modes = MBEDTLS_SSL_TLS1_3_KEY_EXCHANGE_MODE_PSK_ALL, .ticket = &res2.saved};
    run(&after);
    CHECK(after.srv_ret != 0);
    free_run(&after);
    // Fresh tickets for the tests below.
    run_t fresh = {.id = "dana-1", .key = key1, .modes = MBEDTLS_SSL_TLS1_3_KEY_EXCHANGE_MODE_PSK_ALL};
    run(&fresh);
    CHECK_EQ(fresh.srv_ret, 0);

    // Wrong key for a paired name.
    run_t bad = {.id = "dana-1", .key = key2, .modes = MBEDTLS_SSL_TLS1_3_KEY_EXCHANGE_MODE_PSK_ALL};
    run(&bad);
    CHECK(bad.srv_ret != 0);
    CHECK_EQ(bad.srv_ret, MBEDTLS_ERR_SSL_HANDSHAKE_FAILURE);
    CHECK(bad.peer.known);
    CHECK(!bad.peer.resumed);
    free_run(&bad);

    // A name that isn't paired.
    run_t who = {.id = "nobody\n", .key = key1, .modes = MBEDTLS_SSL_TLS1_3_KEY_EXCHANGE_MODE_PSK_ALL};
    run(&who);
    CHECK(who.srv_ret != 0);
    CHECK(!who.peer.known);
    CHECK(strcmp(who.peer.offered, "nobody?") == 0);
    free_run(&who);

    // A removed device's tickets stop working even before the keys change.
    CHECK_EQ(pairlist_remove(&paired, "dana-1"), PAIR_OK);
    run_t gone = {.modes = MBEDTLS_SSL_TLS1_3_KEY_EXCHANGE_MODE_PSK_ALL, .ticket = &fresh.saved};
    run(&gone);
    CHECK(gone.srv_ret != 0);
    CHECK(gone.peer.stale);
    CHECK(strcmp(gone.peer.offered, "dana-1") == 0);
    free_run(&gone);
    CHECK_EQ(pairlist_add(&paired, "dana-1", key1), PAIR_OK);

    // New ticket keys: the old tickets fail and the device does a full
    // handshake.
    CHECK_EQ(tlspsk_tickets_reset(), 0);
    run_t old = {.modes = MBEDTLS_SSL_TLS1_3_KEY_EXCHANGE_MODE_PSK_ALL, .ticket = &fresh.saved};
    run(&old);
    CHECK(old.srv_ret != 0);
    CHECK(!old.peer.resumed);
    free_run(&old);
    run_t again = {.id = "dana-1", .key = key1, .modes = MBEDTLS_SSL_TLS1_3_KEY_EXCHANGE_MODE_PSK_ALL};
    run(&again);
    CHECK_EQ(again.srv_ret, 0);
    CHECK_EQ(again.tickets_got, TLSPSK_TICKETS);
    free_run(&again);

    free_run(&full);
    free_run(&res);
    free_run(&res2);
    free_run(&fresh);
    printf("%d checks, %d failed\n", check_count, check_failures);
    return check_failures != 0;
}
