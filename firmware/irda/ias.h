// SPDX-License-Identifier: GPL-3.0-or-later
// Ported from Frond's core/src/common/ir/Ias.h (C++ to C), with a small
// client added.
//
// The IAS server on LSAP 0 (IrLMP 1.1 section 4, Information Access Service)
// answers GetValueByClass for the classes and attributes added to it. The
// client asks one GetValueByClass of a peer and hands back an integer, such
// as a service's IrDA:TinyTP:LsapSel. Same threading as irlmp.
#ifndef IAS_H
#define IAS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "irlmp.h"

#ifndef IAS_MAX_ATTRS
#define IAS_MAX_ATTRS 12
#endif
#ifndef IAS_MAX_CLASSES
#define IAS_MAX_CLASSES 8
#endif
// Class and attribute names are cut to this.
#define IAS_MAX_NAME 60
// Encoded value: type byte, then the value with its length.
#define IAS_MAX_VALUE 64
// Queries kept for tests and logs; older ones are let go.
#define IAS_KEPT_QUERIES 16
// The longest request taken: a class and an attribute name of up to 255
// bytes each with their lengths. A longer one is dropped whole.
#define IAS_MAX_REQUEST (2 + 2 * 255)

// GetValueByClass return codes. IAS_FAILED is also what the server answers
// to a request it can't read, and the client's own for no connection, no
// answer, or a value that wasn't an integer.
#define IAS_SUCCESS         0
#define IAS_NO_SUCH_CLASS   1
#define IAS_NO_SUCH_ATTRIBUTE 2
#define IAS_FAILED          0xff

typedef struct ias_attr {
    char cls[IAS_MAX_NAME + 1];
    char name[IAS_MAX_NAME + 1];
    uint16_t object;
    uint8_t len;
    uint8_t value[IAS_MAX_VALUE];
} ias_attr;

typedef struct ias_query {
    char cls[IAS_MAX_NAME + 1];
    char name[IAS_MAX_NAME + 1];
    uint8_t result;
} ias_query;

typedef struct ias_server {
    irlmp *lmp;
    ias_attr attrs[IAS_MAX_ATTRS];
    int nattrs;
    char classes[IAS_MAX_CLASSES][IAS_MAX_NAME + 1];
    int nclasses;
    uint8_t pending[IAS_MAX_REQUEST];
    size_t pending_len;
    bool overflow;
    // A reply or ack waiting for room at IrLMP.
    uint8_t out[4 + IAS_MAX_ATTRS * (2 + IAS_MAX_VALUE)];
    size_t out_len;
    // Last queries, oldest first from query_head.
    ias_query queries[IAS_KEPT_QUERIES];
    int query_head, nqueries;
    // Optional, called for each query answered.
    void (*on_query)(void *user, const char *cls, const char *name, uint8_t result);
    void *user;
} ias_server;

// Binds LSAP 0.
bool ias_server_init(ias_server *s, irlmp *lmp);
// Each returns false if the table is full.
bool ias_add_integer(ias_server *s, const char *cls, const char *name, uint32_t value);
bool ias_add_octets(ias_server *s, const char *cls, const char *name, const uint8_t *value, size_t n);
bool ias_add_string(ias_server *s, const char *cls, const char *name, const char *value);
// The i-th kept query, 0 the oldest, or NULL.
const ias_query *ias_server_query(const ias_server *s, int i);

typedef enum ias_client_state {
    IAS_CLIENT_IDLE,
    IAS_CLIENT_CONNECTING,
    IAS_CLIENT_WAITING,
} ias_client_state;

// result is IAS_SUCCESS with value the first integer found, or one of the
// other codes with value 0.
typedef void (*ias_client_done)(void *user, uint8_t result, uint32_t value);

typedef struct ias_client {
    irlmp *lmp;
    uint8_t lsap;
    ias_client_state state;
    uint8_t request[3 + 2 * IAS_MAX_NAME];
    size_t request_len;
    uint8_t reply[IAS_MAX_REQUEST];
    size_t reply_len;
    bool overflow;
    // Request or ack waiting for room at IrLMP.
    bool request_waiting, ack_waiting;
    ias_client_done done;
    void *user;
    // Set to keep the connection to the peer's IAS open after an answer,
    // until ias_client_close. Some peers (Palm) drop the IrLAP link as soon
    // as no LSAP connection is left.
    bool keep_open;
} ias_client;

// Binds local LSAP lsap (irlmp_free_lsap gives one).
bool ias_client_init(ias_client *c, irlmp *lmp, uint8_t lsap);
// Connects to the peer's IAS (or uses the connection kept open), asks,
// disconnects unless keep_open is set and calls done once.
// Returns false if busy, the names are too long or the connect can't go.
bool ias_client_query(ias_client *c, const char *cls, const char *name,
                      ias_client_done done, void *user);
// Closes the connection to the peer's IAS, kept open or connecting or
// with a query under way. A query under way ends with no call to done.
void ias_client_close(ias_client *c);

#endif
