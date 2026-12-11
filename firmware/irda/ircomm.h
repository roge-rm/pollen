// SPDX-License-Identifier: GPL-3.0-or-later
// Ported from Frond's core/src/common/ir/IrComm.h (C++ to C).
//
// IrCOMM (IrDA IrCOMM 1.0) as the DCE end of a serial port: 9-wire and
// 3-wire cooked over Tiny TP, and 3-wire raw straight on IrLMP. Adds
// "IrDA:IrCOMM" to IAS; the Device class is the caller's. One port, one
// connection at a time. Same threading as irlmp.
#ifndef IRCOMM_H
#define IRCOMM_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "irlmp.h"
#include "ias.h"
#include "tinytp.h"

// Service types (IrCOMM section 4.5.2.1).
#define IRCOMM_3WIRE_RAW 0x01
#define IRCOMM_3WIRE     0x02
#define IRCOMM_9WIRE     0x04

// DCE line bits, as in the DCE settings parameter. Each delta bit sits four
// bits below its state.
#define IRCOMM_CTS 0x10
#define IRCOMM_DSR 0x20
#define IRCOMM_RI  0x40
#define IRCOMM_CD  0x80

// Largest SDU we build for the PDA; a smaller one is always allowed.
#ifndef IRCOMM_SDU_MAX
#define IRCOMM_SDU_MAX 2048
#endif

typedef enum ircomm_mode {
    IRCOMM_CLOSED,
    IRCOMM_COOKED,
    IRCOMM_RAW,
} ircomm_mode;

// What sits on the far end of the port. All but guest_lines are required.
typedef struct ircomm_port_ops {
    void (*opened)(void *user);
    void (*closed)(void *user);
    void (*from_guest)(void *user, const uint8_t *data, size_t n);
    // Up to max bytes for the PDA.
    size_t (*to_guest)(void *user, uint8_t *data, size_t max);
    void (*guest_lines)(void *user, bool dtr, bool rts);
    // CTS, DSR, RI and CD now.
    uint8_t (*lines)(void *user);
} ircomm_port_ops;

typedef struct ircomm {
    irlmp *lmp;
    tinytp tp;
    uint8_t raw_lsap;
    const ircomm_port_ops *port;
    void *user;
    ircomm_mode mode;
    // The service type the PDA asked for, 0 until it says.
    uint8_t service_type;
    bool dtr, rts;
    uint8_t lines;
    // Control parameters for the next SDU: at most one DCE line settings.
    uint8_t pending[3];
    uint8_t pending_len;
    uint32_t from_guest, to_guest;
    // The PDA is asked to stop sending (ircomm_hold).
    bool held;
    uint8_t sdu[IRCOMM_SDU_MAX];
} ircomm;

// Asks the PDA to stop sending for now, or lets it go on. Cooked: Tiny TP
// credit is kept back, so a few more PDUs may still come. Raw has no flow
// control of its own, so IrLAP answers RNR and nothing more comes; the whole
// link waits, which is fine while a call has it.
void ircomm_hold(ircomm *c, bool hold);
// Binds Tiny TP on cooked_lsap and, unless raw_lsap is 0, 3-wire raw on
// raw_lsap, and adds them to IAS. Returns false if an LSAP or IAS is full.
bool ircomm_init(ircomm *c, irlmp *lmp, ias_server *ias, uint8_t cooked_lsap, uint8_t raw_lsap,
                 const ircomm_port_ops *port, void *user);

#endif
