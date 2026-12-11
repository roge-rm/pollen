// SPDX-License-Identifier: GPL-3.0-or-later
// Ported from Frond's core/src/common/modem/HayesModem.h (C++ to C), without
// line speed pacing, the dial plan or session saving.
//
// A Hayes-compatible data modem on the PDA's serial port. The owner feeds
// it what the PDA sends (modem_write), takes what goes back (modem_read) and
// calls modem_service often. A dialled call connects to the line, the far
// end of the phone line. Times are milliseconds from any free-running clock;
// guard times and dial times follow it. No allocation and no platform calls.
#ifndef MODEM_H
#define MODEM_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef enum modem_result {
    MODEM_OK = 0,
    MODEM_CONNECT = 1,
    MODEM_RING = 2,
    MODEM_NO_CARRIER = 3,
    MODEM_ERROR = 4,
    MODEM_NO_DIALTONE = 6,
    MODEM_BUSY = 7,
    MODEM_NO_ANSWER = 8,
    // Not a result code: dial_text's answer to keep ringing until
    // modem_dial_done.
    MODEM_WAIT = 100,
} modem_result;

typedef enum modem_state {
    MODEM_OFF,
    MODEM_COMMAND,
    MODEM_DIALLING,
    MODEM_ONLINE,
    MODEM_ONLINE_COMMAND,
} modem_state;

// The longest command line taken after "AT"; a longer one gives ERROR.
#define MODEM_COMMAND_MAX 255
// Bytes held for the PDA. Line data waits while this is full.
#ifndef MODEM_TO_GUEST
#define MODEM_TO_GUEST 512
#endif

// The far end of a call, and hooks for logs. answer, hang_up, from_modem,
// to_modem and carrier are required.
typedef struct modem_ops {
    // The call is up.
    void (*answer)(void *user, uint32_t now);
    // The modem hung up.
    void (*hang_up)(void *user);
    // Data from the PDA.
    void (*from_modem)(void *user, const uint8_t *data, size_t n, uint32_t now);
    // Up to max bytes for the PDA.
    size_t (*to_modem)(void *user, uint8_t *data, size_t max, uint32_t now);
    // False once the far end has hung up.
    bool (*carrier)(void *user, uint32_t now);
    void (*service)(void *user, uint32_t now);
    // A number was dialled, with its digits (0-9, *, #, A-D). Return
    // MODEM_CONNECT to connect, or the result to give instead (BUSY,
    // NO ANSWER, NO DIALTONE, NO CARRIER). Unset connects every number.
    modem_result (*route)(void *user, const char *digits);
    // Optional, asked before route: the dial string as typed after D, up to
    // any ';', with spaces around it trimmed (the last number for DL). Return
    // MODEM_CONNECT to go on to route, a result to give instead, or
    // MODEM_WAIT to keep ringing until modem_dial_done (S7 seconds at most).
    modem_result (*dial_text)(void *user, const char *number);
    // A dial held with MODEM_WAIT was given up before it connected: by the
    // PDA (a key, DTR, power) or S7 running out. Not after modem_dial_done
    // gave a result other than CONNECT.
    void (*dial_abort)(void *user);
    // Each command line run, without its "AT", and each result code given
    // (also those Q1 hides).
    void (*command)(void *user, const char *line);
    void (*result)(void *user, modem_result r);
} modem_ops;

typedef struct modem_options {
    // Shown in CONNECT and ATI0, in bits a second. 0 for 115200.
    unsigned line_speed;
    // Ringing and training after the last digit, before CONNECT.
    uint32_t handshake_ms;
} modem_options;

typedef struct modem {
    const modem_ops *ops;
    void *user;
    modem_options options;
    modem_state state;
    bool dtr;

    // Settings that ATZ and &F restore.
    uint8_t s[256];
    bool echo, quiet, verbose;
    unsigned x, dtr_mode;
    bool pulse;
    unsigned selected;

    char command[MODEM_COMMAND_MAX + 2];
    size_t command_len;
    char last_command[MODEM_COMMAND_MAX + 1];
    char last_number[MODEM_COMMAND_MAX + 1];
    bool holding;
    uint8_t previous;

    // Dialling.
    uint32_t dial_end;
    modem_result dial_result;
    bool dial_stay;
    // dial_text held this dial: waiting for modem_dial_done, and until the
    // call connects or ends.
    bool dial_wait, dial_held;
    uint32_t dial_timeout;

    // Escape: the time of the last PDA byte online, how many escape
    // characters have come in a row each within the guard time, and when
    // the third came.
    uint32_t last_byte;
    unsigned escapes;
    uint32_t escape_at;

    uint8_t to_guest[MODEM_TO_GUEST];
    size_t guest_head, guest_len;
} modem;

// A powered-off modem with factory settings. options may be NULL.
void modem_init(modem *m, const modem_options *options, const modem_ops *ops, void *user);
// Off is an unpowered modem, which hangs up and forgets its settings.
void modem_set_power(modem *m, bool on, uint32_t now);
void modem_set_dtr(modem *m, bool on, uint32_t now);
// Bytes from the PDA.
void modem_write(modem *m, const uint8_t *data, size_t n, uint32_t now);
// Bytes for the PDA.
size_t modem_read(modem *m, uint8_t *data, size_t max);
size_t modem_available(const modem *m);
void modem_service(modem *m, uint32_t now);
// Settles a dial held with MODEM_WAIT: MODEM_CONNECT connects (after the
// handshake time from the dial at the earliest), anything else is given as
// the result. Ignored if no dial is waiting.
void modem_dial_done(modem *m, modem_result r, uint32_t now);

// Off hook: dialling, in a call or holding the line after a dial ending in ';'.
bool modem_off_hook(const modem *m);
// In command mode, on hook, with nothing typed after the last command.
bool modem_idle(const modem *m);
const char *modem_result_text(modem_result r);

#endif
