// SPDX-License-Identifier: GPL-3.0-or-later
// Dial-up over IrCOMM: what a PDA finds when it dials out through Pollen.
// Joins IrCOMM to a Hayes modem, as Frond's core/src/common/ir/IrPhone.cpp
// does, and answers calls with the login prompt from Frond's
// core/src/common/modem/PppServer.cpp, ported to C. PPP itself is the
// owner's: after the prompt the line's bytes go to ppp_rx.
//
// A dial can also be held by the owner (dialup_ops dial) and settled with
// dialup_dial_done: PPP as above, or a data call, where the line's bytes go
// to data_rx and dialup_send's come back, with no prompt (a BBS).
//
// Two ways in, told apart by the first bytes on an idle modem:
// - IR modem: AT commands, a dial, CONNECT, then a login: and Password:
//   prompt that takes anything. The first PPP flag (0x7e) skips the prompt,
//   so a scriptless connection works too.
// - Direct ("IR to a PC"): a 0x7e starts PPP at once, and "CLIENT" (the
//   Windows direct cable handshake) is answered "CLIENTSERVER", then PPP.
//
// Same threading as irlmp. No allocation and no platform calls.
#ifndef DIALUP_H
#define DIALUP_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "ircomm.h"
#include "modem.h"

// Bytes waiting for the PDA from the line: the prompt and PPP.
#ifndef DIALUP_OUT_BUF
#define DIALUP_OUT_BUF 2048
#endif
// The login: prompt comes again this often until something is typed, as
// Palm OS throws away what comes in the first seconds after CONNECT.
#define DIALUP_PROMPT_REPEAT_MS 3000
// With nothing typed at the prompt for this long the line hangs up.
#define DIALUP_LOGIN_TIMEOUT_MS 60000

typedef enum dialup_event {
    DIALUP_EV_OPEN,      // IrCOMM opened; code is the ircomm_mode
    DIALUP_EV_CLOSE,     // IrCOMM closed
    DIALUP_EV_COMMAND,   // an AT command line, text without "AT"
    DIALUP_EV_RESULT,    // a result code, code a modem_result, text its words
    DIALUP_EV_DIRECT,    // direct mode; text "CLIENT" or "PPP"
    DIALUP_EV_PPP,       // PPP starts; code 1 if the prompt was skipped
    DIALUP_EV_HANGUP,    // the call ended
    DIALUP_EV_DATA,      // a data call starts
} dialup_event;

// now_ms and ppp_rx are required.
typedef struct dialup_ops {
    uint32_t (*now_ms)(void *user);
    // The call is up and PPP begins; its bytes follow in ppp_rx.
    void (*ppp_start)(void *user);
    void (*ppp_rx)(void *user, const uint8_t *data, size_t n);
    // The call ended: hang up, IrCOMM closed or the link lost. Never called
    // from inside dialup_hang_up.
    void (*ppp_stop)(void *user);
    // For logs.
    void (*event)(void *user, dialup_event ev, int code, const char *text);
    // Optional. A number was dialled, as typed after ATD up to any ';'
    // (e.g. "T555-1000" or "T bbs.example.com:23"). True holds the call
    // ringing until dialup_dial_done; false goes on to the prompt and PPP.
    bool (*dial)(void *user, const char *number);
    // A data call's bytes from the PDA. Required if dial is set.
    void (*data_rx)(void *user, const uint8_t *data, size_t n);
    // The data call ended, or a held dial was given up before it was
    // settled. Never from inside dialup_hang_up or dialup_dial_done.
    void (*data_stop)(void *user);
    // Optional. True while the owner can't take more data call bytes: the
    // PDA is asked to stop sending (ircomm_hold) until it turns false. A
    // few KB may still come after it turns true.
    bool (*data_full)(void *user);
} dialup_ops;

typedef enum dialup_phase {
    DIALUP_IDLE,
    DIALUP_LOGIN,
    DIALUP_PPP,
    DIALUP_DATA,     // a data call: line bytes to data_rx, no prompt
    DIALUP_DOWN,     // the line hung up; the modem says NO CARRIER next
} dialup_phase;

typedef struct dialup {
    ircomm comm;
    modem mdm;
    const dialup_ops *ops;
    void *user;
    // Set to start PPP straight after CONNECT with no prompt.
    bool no_prompt;
    dialup_phase phase;
    bool direct;
    // ppp_start was called and ppp_stop is owed.
    bool ppp_up;
    // A dial is held for dialup_dial_done.
    bool held;
    // The held dial was settled as a data call, for line_answer.
    bool data_call;
    // data_stop is owed: a dial was held and not settled as PPP or a refusal.
    bool data_owed;
    // "CLIENT" matched so far on an idle modem.
    uint8_t match_len;
    // Direct mode: a 0x7e has gone to PPP, so CLIENT is data from now on.
    bool flag_seen;
    // Login prompt: stage 0 login, 1 password.
    unsigned login_stage;
    uint32_t login_start, prompt_at;
    char typed[65];
    size_t typed_len;
    uint8_t out[DIALUP_OUT_BUF];
    size_t out_head, out_len;
    uint32_t calls;
} dialup;

// Binds IrCOMM (see ircomm_init) with a modem behind it.
bool dialup_init(dialup *d, irlmp *lmp, ias_server *ias, uint8_t cooked_lsap, uint8_t raw_lsap,
                 const dialup_ops *ops, void *user);
// Timers: dial, escape guard, login prompt. Call after irlmp_poll.
void dialup_poll(dialup *d);
// Settles a held dial: MODEM_CONNECT with data for a data call, without for
// the prompt and PPP, or a result to give (NO CARRIER, BUSY...). Ignored if
// no dial is held.
void dialup_dial_done(dialup *d, modem_result r, bool data);
// PPP or data call bytes for the PDA once the call is up. Returns how many fit.
size_t dialup_send(dialup *d, const uint8_t *data, size_t n);
size_t dialup_send_room(const dialup *d);
// The far end hangs up: the modem says NO CARRIER, or direct mode ends.
// ppp_stop or data_stop follows from dialup_poll.
void dialup_hang_up(dialup *d);
// PPP is running.
bool dialup_online(const dialup *d);

#endif
