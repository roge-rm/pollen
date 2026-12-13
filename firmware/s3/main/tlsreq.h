// SPDX-License-Identifier: GPL-3.0-or-later
// The plain parts of the TLS offload (tls.c): the `TLS1 host port` request,
// the ERR codes and replies, session slots and how each session ends. No
// ESP-IDF here, so the host tests can use it.
#ifndef TLSREQ_H
#define TLSREQ_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// Longest request line, CR LF included.
#define TLSREQ_LINE_MAX 300
#define TLSREQ_HOST_MAX 253
#define TLS_SESSIONS_MAX 3
// Seconds.
#define TLS_REQUEST_WAIT 10
#define TLS_PSK_WAIT 30         // the PSK handshake on 4444, about 16 s on the Dana
#define TLS_CONNECT_WAIT 15
#define TLS_TOTAL_WAIT 40       // lookup, connect and handshake together
#define TLS_IDLE_SECS (30 * 60)
// Certificates can't be checked with a clock before this (2024-01-01 UTC).
#define TLS_CLOCK_MIN 1704067200

typedef enum {
    TLS_ERR_OFF,
    TLS_ERR_BUSY,
    TLS_ERR_BADREQ,
    TLS_ERR_DNS,
    TLS_ERR_CONNECT,
    TLS_ERR_TIMEOUT,
    TLS_ERR_CLOCK,
    TLS_ERR_CERT,
    TLS_ERR_TLS,
    TLS_ERR_NOWIFI,
    TLS_ERR_COUNT,
} tls_err;

// The code word for the reply, e.g. "CERT".
const char *tls_err_name(tls_err e);
// A few words for the screen, e.g. "certificate".
const char *tls_err_note(tls_err e);

typedef enum {
    TLSREQ_MORE,    // no line end yet, read more
    TLSREQ_OK,
    TLSREQ_BAD,     // *why says what was wrong
} tlsreq_result;

// Looks for the request at the start of buf (len bytes so far). On OK, host
// and port are filled and *used is the line's length with its CR LF; any
// bytes after it are the PDA's first data.
tlsreq_result tlsreq_parse(const char *buf, size_t len, char host[TLSREQ_HOST_MAX + 1],
                           uint16_t *port, size_t *used, const char **why);

// A DNS name or IPv4 address made of letters, digits, '-', '_' and dots.
bool tlsreq_host_ok(const char *host);

// "ERR CODE text\r\n" into out; text is cut and anything but printable
// ASCII becomes '?'. Returns the length.
size_t tls_err_reply(char *out, size_t size, tls_err e, const char *text);

// What a connect errno means: NOWIFI for no route, else CONNECT.
tls_err tls_err_for_connect(int err);

// mbedTLS values copied here so this file needs no mbedTLS; tls.c checks
// they match.
#define TLSREQ_MBEDTLS_CERT_VERIFY_FAILED (-0x2700)
#define TLSREQ_BADCERT_EXPIRED     0x01
#define TLSREQ_BADCERT_REVOKED     0x02
#define TLSREQ_BADCERT_CN_MISMATCH 0x04
#define TLSREQ_BADCERT_NOT_TRUSTED 0x08
#define TLSREQ_BADCERT_FUTURE      0x0200

// A failed handshake: CERT when the chain or name didn't check out, TIMEOUT
// when our own wait ran out, else TLS.
tls_err tls_err_for_handshake(int ret, bool timed_out);
// The main reason a certificate failed, from mbedTLS's verify flags.
const char *tls_cert_why(uint32_t flags);

// Session slots, a bit each. take returns the slot or -1 when all are used.
int tls_slot_take(uint8_t *used);
void tls_slot_give(uint8_t *used, int slot);
int tls_slot_count(uint8_t used);

// How a session that got OK ended.
typedef enum {
    TLS_END_PDA_CLOSED,     // EOF from the PDA
    TLS_END_PDA_ERROR,      // reset or error on the PDA's side
    TLS_END_SERVER_CLOSED,  // close_notify or EOF from the server
    TLS_END_SERVER_ERROR,   // reset, bad record or other TLS error
    TLS_END_IDLE,           // nothing either way for TLS_IDLE_SECS
    TLS_END_CALL,           // the dial-up call ended
} tls_end;

const char *tls_end_text(tls_end e);
// RST to the PDA for errors, FIN for clean closes.
bool tls_end_resets_pda(tls_end e);
// Errors get a note on the screen.
bool tls_end_is_error(tls_end e);

#endif
