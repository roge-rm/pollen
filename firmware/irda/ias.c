// SPDX-License-Identifier: GPL-3.0-or-later
// Ported from Frond's core/src/common/ir/Ias.cpp (C++ to C), with a small
// client added.
#include "ias.h"
#include <string.h>

// IAP control byte: last frame, acknowledge, then the opcode.
#define IAP_LAST 0x80
#define IAP_ACK 0x40
#define IAP_OPCODE 0x3f
#define GET_VALUE_BY_CLASS 0x04
#define TYPE_MISSING 0
#define TYPE_INTEGER 1
#define TYPE_OCTETS 2
#define TYPE_STRING 3

static void copy_name(char *out, const char *in, size_t n)
{
    if (n > IAS_MAX_NAME) {
        n = IAS_MAX_NAME;
    }
    memcpy(out, in, n);
    out[n] = 0;
}

// --- Server ---

static bool add(ias_server *s, const char *cls, const char *name, const uint8_t *value, size_t n)
{
    if (s->nattrs >= IAS_MAX_ATTRS || n > IAS_MAX_VALUE) {
        return false;
    }
    int c = 0;
    while (c < s->nclasses && strncmp(s->classes[c], cls, IAS_MAX_NAME) != 0) {
        c++;
    }
    if (c == s->nclasses) {
        if (s->nclasses >= IAS_MAX_CLASSES) {
            return false;
        }
        copy_name(s->classes[c], cls, strlen(cls));
        s->nclasses++;
    }
    ias_attr *a = &s->attrs[s->nattrs++];
    copy_name(a->cls, cls, strlen(cls));
    copy_name(a->name, name, strlen(name));
    a->object = (uint16_t)c;
    a->len = (uint8_t)n;
    memcpy(a->value, value, n);
    return true;
}

bool ias_add_integer(ias_server *s, const char *cls, const char *name, uint32_t value)
{
    const uint8_t v[5] = {TYPE_INTEGER, (uint8_t)(value >> 24), (uint8_t)(value >> 16),
                          (uint8_t)(value >> 8), (uint8_t)value};
    return add(s, cls, name, v, sizeof(v));
}

bool ias_add_octets(ias_server *s, const char *cls, const char *name, const uint8_t *value, size_t n)
{
    uint8_t v[IAS_MAX_VALUE];
    if (n + 3 > sizeof(v)) {
        return false;
    }
    v[0] = TYPE_OCTETS;
    v[1] = (uint8_t)(n >> 8);
    v[2] = (uint8_t)n;
    memcpy(v + 3, value, n);
    return add(s, cls, name, v, n + 3);
}

bool ias_add_string(ias_server *s, const char *cls, const char *name, const char *value)
{
    uint8_t v[IAS_MAX_VALUE];
    size_t n = strlen(value);
    if (n + 3 > sizeof(v)) {
        n = sizeof(v) - 3;
    }
    v[0] = TYPE_STRING;
    v[1] = 0x00;   // ASCII
    v[2] = (uint8_t)n;
    memcpy(v + 3, value, n);
    return add(s, cls, name, v, n + 3);
}

const ias_query *ias_server_query(const ias_server *s, int i)
{
    if (i < 0 || i >= s->nqueries) {
        return NULL;
    }
    return &s->queries[(s->query_head + i) % IAS_KEPT_QUERIES];
}

static bool name_is(const char *name, const uint8_t *p, size_t n)
{
    return strlen(name) == n && memcmp(name, p, n) == 0;
}

// Sends the waiting reply or ack if IrLMP has room; tried again from pump.
static void server_send(ias_server *s)
{
    if (s->out_len && irlmp_data_request(s->lmp, IRLMP_IAS_LSAP, NULL, 0, s->out, s->out_len)) {
        s->out_len = 0;
    }
}

// Unsupported operations and requests we can't read answer with the opcode
// and 0xff.
static void fail(ias_server *s, uint8_t opcode)
{
    s->out[0] = (uint8_t)(IAP_LAST | opcode);
    s->out[1] = IAS_FAILED;
    s->out_len = 2;
    server_send(s);
}

static void request(ias_server *s, uint8_t opcode, const uint8_t *r, size_t n)
{
    if (opcode != GET_VALUE_BY_CLASS || n < 1) {
        fail(s, opcode);
        return;
    }
    size_t i = 0;
    size_t clen = r[i++];
    if (i + clen >= n) {
        fail(s, opcode);
        return;
    }
    const uint8_t *cls = r + i;
    i += clen;
    size_t alen = r[i++];
    if (i + alen > n) {
        fail(s, opcode);
        return;
    }
    const uint8_t *attr = r + i;

    bool known = false;
    for (int c = 0; c < s->nclasses; c++) {
        known |= name_is(s->classes[c], cls, clen);
    }
    uint8_t *reply = s->out;
    size_t len = 4;
    int found = 0;
    for (int k = 0; k < s->nattrs; k++) {
        const ias_attr *a = &s->attrs[k];
        if (name_is(a->cls, cls, clen) && name_is(a->name, attr, alen)) {
            reply[len++] = (uint8_t)(a->object >> 8);
            reply[len++] = (uint8_t)a->object;
            memcpy(reply + len, a->value, a->len);
            len += a->len;
            found++;
        }
    }
    uint8_t result = !known ? IAS_NO_SUCH_CLASS : !found ? IAS_NO_SUCH_ATTRIBUTE : IAS_SUCCESS;
    reply[0] = IAP_LAST | GET_VALUE_BY_CLASS;
    reply[1] = result;
    if (result == IAS_SUCCESS) {
        reply[2] = (uint8_t)(found >> 8);
        reply[3] = (uint8_t)found;
    } else {
        len = 2;
    }

    ias_query *q;
    if (s->nqueries < IAS_KEPT_QUERIES) {
        q = &s->queries[(s->query_head + s->nqueries++) % IAS_KEPT_QUERIES];
    } else {
        q = &s->queries[s->query_head];
        s->query_head = (s->query_head + 1) % IAS_KEPT_QUERIES;
    }
    copy_name(q->cls, (const char *)cls, clen);
    copy_name(q->name, (const char *)attr, alen);
    q->result = result;
    if (s->on_query) {
        s->on_query(s->user, q->cls, q->name, result);
    }
    // Ours always fit in one frame at the smallest data size for a few
    // attributes; a reply too big for the link isn't sent.
    if (len + 2 > irlap_max_data(s->lmp->lap)) {
        fail(s, opcode);
        return;
    }
    s->out_len = len;
    server_send(s);
}

static bool server_connect(void *user, uint8_t peer, const uint8_t *data, size_t n,
                           uint8_t *reply, size_t *reply_len)
{
    (void)peer; (void)data; (void)n; (void)reply; (void)reply_len;
    ias_server *s = user;
    s->pending_len = 0;
    s->overflow = false;
    s->out_len = 0;
    return true;
}

static void server_disconnect(void *user, uint8_t reason)
{
    (void)reason;
    ias_server *s = user;
    s->pending_len = 0;
    s->overflow = false;
    s->out_len = 0;
}

static void server_data(void *user, const uint8_t *data, size_t n)
{
    ias_server *s = user;
    if (!n) {
        return;
    }
    uint8_t ctl = data[0];
    // An acknowledgement of one of our frames; ours always fit in one.
    if ((ctl & IAP_ACK) && n == 1) {
        return;
    }
    // A request in several frames comes with the opcode in each and the last
    // one marked.
    if (!s->overflow && s->pending_len + n - 1 <= IAS_MAX_REQUEST) {
        memcpy(s->pending + s->pending_len, data + 1, n - 1);
        s->pending_len += n - 1;
    } else {
        s->overflow = true;
        s->pending_len = 0;
    }
    if (!(ctl & IAP_LAST)) {
        // Ask for the next frame of the request.
        s->out[0] = (uint8_t)(IAP_ACK | (ctl & IAP_OPCODE));
        s->out_len = 1;
        server_send(s);
        return;
    }
    size_t len = s->pending_len;
    s->pending_len = 0;
    if (s->overflow) {
        s->overflow = false;
        fail(s, ctl & IAP_OPCODE);
        return;
    }
    request(s, ctl & IAP_OPCODE, s->pending, len);
}

static void server_pump(void *user)
{
    server_send(user);
}

static const irlmp_lsap_ops server_ops = {
    .connect_indication = server_connect,
    .data_indication = server_data,
    .disconnect_indication = server_disconnect,
    .pump = server_pump,
};

bool ias_server_init(ias_server *s, irlmp *lmp)
{
    memset(s, 0, sizeof(*s));
    s->lmp = lmp;
    return irlmp_bind(lmp, IRLMP_IAS_LSAP, &server_ops, s);
}

// --- Client ---

static void client_finish(ias_client *c, uint8_t result, uint32_t value)
{
    bool was_connected = irlmp_connected(c->lmp, c->lsap);
    c->state = IAS_CLIENT_IDLE;
    c->request_waiting = c->ack_waiting = false;
    if (was_connected && !c->keep_open) {
        irlmp_disconnect_request(c->lmp, c->lsap, IRLMP_USER_REQUEST);
    }
    if (c->done) {
        c->done(c->user, result, value);
    }
}

// Finds the first integer in a GetValueByClass reply: result, count, then
// each object id, type and value.
static void client_reply(ias_client *c, const uint8_t *r, size_t n)
{
    if (n < 1) {
        client_finish(c, IAS_FAILED, 0);
        return;
    }
    if (r[0] != IAS_SUCCESS) {
        client_finish(c, r[0], 0);
        return;
    }
    if (n < 3) {
        client_finish(c, IAS_FAILED, 0);
        return;
    }
    unsigned count = (unsigned)r[1] << 8 | r[2];
    size_t i = 3;
    for (unsigned k = 0; k < count; k++) {
        if (i + 3 > n) {
            break;
        }
        uint8_t type = r[i + 2];
        i += 3;
        if (type == TYPE_INTEGER) {
            if (i + 4 > n) {
                break;
            }
            uint32_t v = (uint32_t)r[i] << 24 | (uint32_t)r[i + 1] << 16 | (uint32_t)r[i + 2] << 8 | r[i + 3];
            client_finish(c, IAS_SUCCESS, v);
            return;
        } else if (type == TYPE_OCTETS) {
            if (i + 2 > n) {
                break;
            }
            i += 2 + ((size_t)r[i] << 8 | r[i + 1]);
        } else if (type == TYPE_STRING) {
            if (i + 2 > n) {
                break;
            }
            i += 2 + r[i + 1];
        } else if (type != TYPE_MISSING) {
            break;
        }
    }
    client_finish(c, IAS_FAILED, 0);
}

// Sends the waiting request or ack if IrLMP has room; tried again from pump.
static void client_send(ias_client *c)
{
    if (c->request_waiting
        && irlmp_data_request(c->lmp, c->lsap, NULL, 0, c->request, c->request_len)) {
        c->request_waiting = false;
    }
    const uint8_t ack = IAP_ACK | GET_VALUE_BY_CLASS;
    if (c->ack_waiting && irlmp_data_request(c->lmp, c->lsap, NULL, 0, &ack, 1)) {
        c->ack_waiting = false;
    }
}

static void client_pump(void *user)
{
    client_send(user);
}

static void client_confirm(void *user, const uint8_t *data, size_t n)
{
    (void)data; (void)n;
    ias_client *c = user;
    c->state = IAS_CLIENT_WAITING;
    c->reply_len = 0;
    c->overflow = false;
    c->request_waiting = true;
    client_send(c);
}

static void client_data(void *user, const uint8_t *data, size_t n)
{
    ias_client *c = user;
    if (c->state != IAS_CLIENT_WAITING || !n) {
        return;
    }
    uint8_t ctl = data[0];
    if ((ctl & IAP_OPCODE) != GET_VALUE_BY_CLASS || (ctl & IAP_ACK)) {
        return;
    }
    if (!c->overflow && c->reply_len + n - 1 <= sizeof(c->reply)) {
        memcpy(c->reply + c->reply_len, data + 1, n - 1);
        c->reply_len += n - 1;
    } else {
        c->overflow = true;
    }
    if (!(ctl & IAP_LAST)) {
        // Ask for the next frame of the reply.
        c->ack_waiting = true;
        client_send(c);
        return;
    }
    if (c->overflow) {
        client_finish(c, IAS_FAILED, 0);
    } else {
        client_reply(c, c->reply, c->reply_len);
    }
}

static void client_disconnect(void *user, uint8_t reason)
{
    (void)reason;
    ias_client *c = user;
    if (c->state != IAS_CLIENT_IDLE) {
        client_finish(c, IAS_FAILED, 0);
    }
}

static const irlmp_lsap_ops client_ops = {
    .connect_confirm = client_confirm,
    .data_indication = client_data,
    .disconnect_indication = client_disconnect,
    .pump = client_pump,
};

bool ias_client_init(ias_client *c, irlmp *lmp, uint8_t lsap)
{
    memset(c, 0, sizeof(*c));
    c->lmp = lmp;
    c->lsap = lsap;
    return irlmp_bind(lmp, lsap, &client_ops, c);
}

bool ias_client_query(ias_client *c, const char *cls, const char *name,
                      ias_client_done done, void *user)
{
    size_t clen = strlen(cls), alen = strlen(name);
    if (c->state != IAS_CLIENT_IDLE || clen > IAS_MAX_NAME || alen > IAS_MAX_NAME) {
        return false;
    }
    uint8_t *p = c->request;
    *p++ = IAP_LAST | GET_VALUE_BY_CLASS;
    *p++ = (uint8_t)clen;
    memcpy(p, cls, clen);
    p += clen;
    *p++ = (uint8_t)alen;
    memcpy(p, name, alen);
    p += alen;
    c->request_len = (size_t)(p - c->request);
    if (c->request_len + 2 > irlap_max_data(c->lmp->lap)) {
        return false;
    }
    c->done = done;
    c->user = user;
    if (irlmp_connected(c->lmp, c->lsap)) {
        // Still connected from the last query.
        client_confirm(c, NULL, 0);
        return true;
    }
    if (!irlmp_connect_request(c->lmp, c->lsap, IRLMP_IAS_LSAP, NULL, 0)) {
        return false;
    }
    c->state = IAS_CLIENT_CONNECTING;
    return true;
}

void ias_client_close(ias_client *c)
{
    c->state = IAS_CLIENT_IDLE;
    c->request_waiting = c->ack_waiting = false;
    irlmp_disconnect_request(c->lmp, c->lsap, IRLMP_USER_REQUEST);
}
