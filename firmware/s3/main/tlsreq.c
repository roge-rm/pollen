// SPDX-License-Identifier: GPL-3.0-or-later
// See tlsreq.h.
#include "tlsreq.h"
#include <errno.h>
#include <string.h>

static const char *const names[TLS_ERR_COUNT] = {
    "OFF", "BUSY", "BADREQ", "DNS", "CONNECT", "TIMEOUT", "CLOCK", "CERT", "TLS", "NOWIFI",
};

static const char *const notes[TLS_ERR_COUNT] = {
    "offload is off", "all sessions busy", "bad request", "name not found",
    "couldn't connect", "no answer", "clock not set", "certificate", "handshake",
    "no Wi-Fi",
};

const char *tls_err_name(tls_err e)
{
    return (unsigned)e < TLS_ERR_COUNT ? names[e] : "TLS";
}

const char *tls_err_note(tls_err e)
{
    return (unsigned)e < TLS_ERR_COUNT ? notes[e] : "error";
}

bool tlsreq_host_ok(const char *host)
{
    size_t n = strlen(host);
    if (n == 0 || n > TLSREQ_HOST_MAX) {
        return false;
    }
    size_t label = 0;
    for (size_t i = 0; i < n; i++) {
        char c = host[i];
        if (c == '.') {
            // No empty labels, so no leading, trailing or double dots.
            if (label == 0) {
                return false;
            }
            label = 0;
            continue;
        }
        bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
                  c == '-' || c == '_';
        if (!ok || (c == '-' && label == 0) || ++label > 63) {
            return false;
        }
    }
    return label > 0;
}

static bool port_parse(const char *s, size_t n, uint16_t *port)
{
    if (n == 0 || n > 5) {
        return false;
    }
    uint32_t v = 0;
    for (size_t i = 0; i < n; i++) {
        if (s[i] < '0' || s[i] > '9') {
            return false;
        }
        v = v * 10 + (uint32_t)(s[i] - '0');
    }
    if (v < 1 || v > 65535) {
        return false;
    }
    *port = (uint16_t)v;
    return true;
}

tlsreq_result tlsreq_parse(const char *buf, size_t len, char host[TLSREQ_HOST_MAX + 1],
                           uint16_t *port, size_t *used, const char **why)
{
    *why = "";
    const char *nl = memchr(buf, '\n', len);
    if (!nl) {
        if (len >= TLSREQ_LINE_MAX) {
            *why = "request too long";
            return TLSREQ_BAD;
        }
        return TLSREQ_MORE;
    }
    size_t line = (size_t)(nl - buf) + 1;
    if (line > TLSREQ_LINE_MAX) {
        *why = "request too long";
        return TLSREQ_BAD;
    }
    if (line < 2 || buf[line - 2] != '\r') {
        *why = "request must end in CR LF";
        return TLSREQ_BAD;
    }
    // Exactly three words with one space between each.
    size_t n = line - 2;
    const char *sp1 = memchr(buf, ' ', n);
    const char *sp2 = sp1 ? memchr(sp1 + 1, ' ', n - (size_t)(sp1 + 1 - buf)) : NULL;
    if (!sp1 || !sp2 || memchr(sp2 + 1, ' ', n - (size_t)(sp2 + 1 - buf)) ||
        (size_t)(sp1 - buf) != 4 || memcmp(buf, "TLS1", 4) != 0) {
        *why = "expected TLS1 host port";
        return TLSREQ_BAD;
    }
    size_t hlen = (size_t)(sp2 - sp1 - 1);
    if (hlen == 0 || hlen > TLSREQ_HOST_MAX) {
        *why = "bad host";
        return TLSREQ_BAD;
    }
    memcpy(host, sp1 + 1, hlen);
    host[hlen] = 0;
    if (memchr(host, 0, hlen) || !tlsreq_host_ok(host)) {
        host[0] = 0;
        *why = "bad host";
        return TLSREQ_BAD;
    }
    if (!port_parse(sp2 + 1, n - (size_t)(sp2 + 1 - buf), port)) {
        host[0] = 0;
        *why = "bad port";
        return TLSREQ_BAD;
    }
    *used = line;
    return TLSREQ_OK;
}

size_t tls_err_reply(char *out, size_t size, tls_err e, const char *text)
{
    if (size == 0) {
        return 0;
    }
    const char *name = tls_err_name(e);
    size_t n = 0;
    const char *parts[] = {"ERR ", name, text && *text ? " " : "", text ? text : ""};
    // Room is kept for the CR LF and the terminator.
    for (size_t p = 0; p < 4; p++) {
        for (const char *s = parts[p]; *s && n + 3 < size; s++) {
            char c = *s;
            out[n++] = c >= 0x20 && c < 0x7f ? c : '?';
        }
    }
    if (n + 3 <= size) {
        out[n++] = '\r';
        out[n++] = '\n';
    }
    out[n] = 0;
    return n;
}

tls_err tls_err_for_connect(int err)
{
    switch (err) {
    case ENETUNREACH:
    case ENETDOWN:
    case EHOSTUNREACH:
        return TLS_ERR_NOWIFI;
    case ETIMEDOUT:
        return TLS_ERR_TIMEOUT;
    default:
        return TLS_ERR_CONNECT;
    }
}

tls_err tls_err_for_handshake(int ret, bool timed_out)
{
    if (ret == TLSREQ_MBEDTLS_CERT_VERIFY_FAILED) {
        return TLS_ERR_CERT;
    }
    return timed_out ? TLS_ERR_TIMEOUT : TLS_ERR_TLS;
}

const char *tls_cert_why(uint32_t flags)
{
    if (flags & TLSREQ_BADCERT_CN_MISMATCH) {
        return "name doesn't match";
    }
    if (flags & TLSREQ_BADCERT_NOT_TRUSTED) {
        return "not trusted";
    }
    if (flags & TLSREQ_BADCERT_EXPIRED) {
        return "expired";
    }
    if (flags & TLSREQ_BADCERT_FUTURE) {
        return "not valid yet";
    }
    if (flags & TLSREQ_BADCERT_REVOKED) {
        return "revoked";
    }
    return "certificate check failed";
}

int tls_slot_take(uint8_t *used)
{
    for (int i = 0; i < TLS_SESSIONS_MAX; i++) {
        if (!(*used & (1u << i))) {
            *used |= (uint8_t)(1u << i);
            return i;
        }
    }
    return -1;
}

void tls_slot_give(uint8_t *used, int slot)
{
    if (slot >= 0 && slot < TLS_SESSIONS_MAX) {
        *used &= (uint8_t)~(1u << slot);
    }
}

int tls_slot_count(uint8_t used)
{
    int n = 0;
    for (int i = 0; i < TLS_SESSIONS_MAX; i++) {
        n += (used >> i) & 1;
    }
    return n;
}

const char *tls_end_text(tls_end e)
{
    switch (e) {
    case TLS_END_PDA_CLOSED:
        return "PDA closed";
    case TLS_END_PDA_ERROR:
        return "PDA reset";
    case TLS_END_SERVER_CLOSED:
        return "server closed";
    case TLS_END_SERVER_ERROR:
        return "server error";
    case TLS_END_IDLE:
        return "idle 30 min";
    case TLS_END_CALL:
        return "call ended";
    }
    return "ended";
}

bool tls_end_resets_pda(tls_end e)
{
    return e == TLS_END_PDA_ERROR || e == TLS_END_SERVER_ERROR || e == TLS_END_CALL;
}

bool tls_end_is_error(tls_end e)
{
    return e == TLS_END_SERVER_ERROR;
}
