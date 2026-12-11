// SPDX-License-Identifier: GPL-3.0-or-later
// A minimal Telnet filter for a BBS call. Pure C, tested on the host.
//
// From the server: IAC commands and subnegotiation are taken out, IAC IAC
// is one 0xff, and CR NUL is CR. Option requests are answered: WILL ECHO
// and WILL SGA get DO, any other WILL gets DONT and every DO gets WONT.
// To the server: 0xff is doubled and a CR not followed by LF is sent as
// CR NUL. A CR that ends a chunk is held until the next byte comes, or
// until telnet_flush_to_server once there's nothing more.
//
// In raw mode both ways pass bytes as they are.
#ifndef TELNET_H
#define TELNET_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define TELNET_IAC  255
#define TELNET_DONT 254
#define TELNET_DO   253
#define TELNET_WONT 252
#define TELNET_WILL 251
#define TELNET_SB   250
#define TELNET_SE   240
#define TELNET_OPT_ECHO 1
#define TELNET_OPT_SGA  3

typedef struct {
    bool raw;
    uint8_t state;
    uint8_t verb;           // WILL, WONT, DO or DONT waiting for its option
    bool echo, sga;         // agreed to the server doing these
    bool cr_held;           // to the server: a CR waiting for its next byte
} telnet;

void telnet_init(telnet *t, bool raw);

// Bytes from the server. The data for the PDA goes to out (room for n
// bytes), the answers for the server to reply (room for n + 3 bytes).
// Returns the data length; *reply_len gets the answers' length.
size_t telnet_from_server(telnet *t, const uint8_t *in, size_t n, uint8_t *out,
                          uint8_t *reply, size_t *reply_len);

// Bytes from the PDA, for the server, into out (size bytes). Stops before
// a byte whose encoding wouldn't fit. Returns the length written; *taken
// gets how many input bytes it used.
size_t telnet_to_server(telnet *t, const uint8_t *in, size_t n, uint8_t *out, size_t size,
                        size_t *taken);
// A held CR as CR NUL, when nothing more is waiting from the PDA. Returns
// the length written (0, or 2 if size allows).
size_t telnet_flush_to_server(telnet *t, uint8_t *out, size_t size);

#endif
