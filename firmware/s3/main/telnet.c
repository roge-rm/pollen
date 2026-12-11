// SPDX-License-Identifier: GPL-3.0-or-later
// Telnet filter. See telnet.h.
#include "telnet.h"
#include <string.h>

enum {
    ST_DATA,
    ST_CR,          // after a CR: a NUL is dropped
    ST_IAC,
    ST_OPTION,      // after WILL, WONT, DO or DONT
    ST_SB,          // inside subnegotiation
    ST_SB_IAC,
};

void telnet_init(telnet *t, bool raw)
{
    memset(t, 0, sizeof(*t));
    t->raw = raw;
}

static void answer(uint8_t *reply, size_t *len, uint8_t verb, uint8_t opt)
{
    reply[(*len)++] = TELNET_IAC;
    reply[(*len)++] = verb;
    reply[(*len)++] = opt;
}

// Agreed options are only answered when they change, so a server that asks
// again doesn't start a loop.
static void option(telnet *t, uint8_t verb, uint8_t opt, uint8_t *reply, size_t *len)
{
    bool *agreed = opt == TELNET_OPT_ECHO ? &t->echo : opt == TELNET_OPT_SGA ? &t->sga : NULL;
    switch (verb) {
    case TELNET_WILL:
        if (!agreed) {
            answer(reply, len, TELNET_DONT, opt);
        } else if (!*agreed) {
            *agreed = true;
            answer(reply, len, TELNET_DO, opt);
        }
        break;
    case TELNET_WONT:
        if (agreed && *agreed) {
            *agreed = false;
            answer(reply, len, TELNET_DONT, opt);
        }
        break;
    case TELNET_DO:
        answer(reply, len, TELNET_WONT, opt);
        break;
    default:
        // DONT: we never do anything, so nothing changes.
        break;
    }
}

size_t telnet_from_server(telnet *t, const uint8_t *in, size_t n, uint8_t *out,
                          uint8_t *reply, size_t *reply_len)
{
    *reply_len = 0;
    if (t->raw) {
        memcpy(out, in, n);
        return n;
    }
    size_t len = 0;
    for (size_t i = 0; i < n; i++) {
        uint8_t b = in[i];
        switch (t->state) {
        case ST_CR:
            t->state = ST_DATA;
            if (b == 0) {
                break;
            }
            // fall through
        case ST_DATA:
            if (b == TELNET_IAC) {
                t->state = ST_IAC;
            } else {
                out[len++] = b;
                if (b == '\r') {
                    t->state = ST_CR;
                }
            }
            break;
        case ST_IAC:
            if (b == TELNET_IAC) {
                out[len++] = b;
                t->state = ST_DATA;
            } else if (b >= TELNET_WILL && b <= TELNET_DONT) {
                t->verb = b;
                t->state = ST_OPTION;
            } else if (b == TELNET_SB) {
                t->state = ST_SB;
            } else {
                // NOP, GA, AYT and the rest: dropped.
                t->state = ST_DATA;
            }
            break;
        case ST_OPTION:
            option(t, t->verb, b, reply, reply_len);
            t->state = ST_DATA;
            break;
        case ST_SB:
            if (b == TELNET_IAC) {
                t->state = ST_SB_IAC;
            }
            break;
        case ST_SB_IAC:
            t->state = b == TELNET_SE ? ST_DATA : ST_SB;
            break;
        }
    }
    return len;
}

size_t telnet_to_server(telnet *t, const uint8_t *in, size_t n, uint8_t *out, size_t size,
                        size_t *taken)
{
    size_t len = 0, i = 0;
    if (t->cr_held && n) {
        // The held CR: CR LF goes as it is, anything else after CR NUL.
        size_t need = in[0] == '\n' ? 1 : 2;
        if (need > size) {
            *taken = 0;
            return 0;
        }
        out[len++] = '\r';
        if (need == 2) {
            out[len++] = 0;
        }
        t->cr_held = false;
    }
    for (; i < n; i++) {
        uint8_t b = in[i];
        if (!t->raw && b == '\r' && i + 1 == n) {
            t->cr_held = true;
            i++;
            break;
        }
        bool cr_nul = !t->raw && b == '\r' && in[i + 1] != '\n';
        size_t need = !t->raw && (b == TELNET_IAC || cr_nul) ? 2 : 1;
        if (len + need > size) {
            break;
        }
        out[len++] = b;
        if (need == 2) {
            out[len++] = b == TELNET_IAC ? TELNET_IAC : 0;
        }
    }
    *taken = i;
    return len;
}

size_t telnet_flush_to_server(telnet *t, uint8_t *out, size_t size)
{
    if (!t->cr_held || size < 2) {
        return 0;
    }
    out[0] = '\r';
    out[1] = 0;
    t->cr_held = false;
    return 2;
}
