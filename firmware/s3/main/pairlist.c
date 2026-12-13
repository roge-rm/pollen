// SPDX-License-Identifier: GPL-3.0-or-later
// See pairlist.h.
#include "pairlist.h"
#include <stdio.h>
#include <string.h>

const char *pairlist_result_text(pair_result r)
{
    switch (r) {
    case PAIR_OK:
        return "done";
    case PAIR_FULL:
        return "8 devices already";
    case PAIR_BADNAME:
        return "names are 1 to 16 of a-z, 0-9 and -";
    case PAIR_TAKEN:
        return "name taken";
    case PAIR_MISSING:
        return "no device with that name";
    default:
        return "couldn't save it";
    }
}

size_t pairlist_base32(const uint8_t *in, size_t n, char *out, size_t size)
{
    static const char abc[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZ234567";
    size_t len = (n * 8 + 4) / 5;
    if (size < len + 1) {
        return 0;
    }
    uint32_t acc = 0;
    int bits = 0;
    size_t o = 0;
    for (size_t i = 0; i < n; i++) {
        acc = (acc << 8) | in[i];
        bits += 8;
        while (bits >= 5) {
            bits -= 5;
            out[o++] = abc[(acc >> bits) & 31];
        }
    }
    // The last bits, padded with zeros on the right.
    if (bits) {
        out[o++] = abc[(acc << (5 - bits)) & 31];
    }
    out[o] = 0;
    return o;
}

void pairlist_key_lines(const uint8_t key[PAIR_KEY_LEN], char l1[PAIR_KEY_LINE], char l2[PAIR_KEY_LINE])
{
    char b[PAIR_KEY_CHARS + 1];
    pairlist_base32(key, PAIR_KEY_LEN, b, sizeof(b));
    char *out = l1;
    size_t o = 0;
    for (int i = 0; i < PAIR_KEY_CHARS; i++) {
        if (i == 16) {
            out[o] = 0;
            out = l2;
            o = 0;
        } else if (i && i % 4 == 0) {
            out[o++] = ' ';
        }
        out[o++] = b[i];
    }
    out[o] = 0;
    pairlist_wipe(b, sizeof(b));
}

bool pairlist_name_ok(const char *id)
{
    size_t n = strlen(id);
    if (n < 1 || n > PAIR_ID_MAX) {
        return false;
    }
    for (size_t i = 0; i < n; i++) {
        char c = id[i];
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-')) {
            return false;
        }
    }
    return true;
}

int pairlist_find(const pair_list *l, const uint8_t *id, size_t len)
{
    for (int i = 0; i < l->count; i++) {
        if (strlen(l->dev[i].id) == len && memcmp(l->dev[i].id, id, len) == 0) {
            return i;
        }
    }
    return -1;
}

static int find_name(const pair_list *l, const char *id)
{
    return pairlist_find(l, (const uint8_t *)id, strlen(id));
}

bool pairlist_next_name(const pair_list *l, char out[PAIR_ID_MAX + 1])
{
    // PAIR_MAX + 1 numbers always leave one free.
    for (int n = 1; n <= PAIR_MAX + 1; n++) {
        snprintf(out, PAIR_ID_MAX + 1, "%s-%d", PAIR_BASE, n);
        if (find_name(l, out) < 0) {
            return true;
        }
    }
    out[0] = 0;
    return false;
}

pair_result pairlist_add(pair_list *l, const char *id, const uint8_t key[PAIR_KEY_LEN])
{
    if (!pairlist_name_ok(id)) {
        return PAIR_BADNAME;
    }
    if (find_name(l, id) >= 0) {
        return PAIR_TAKEN;
    }
    if (l->count >= PAIR_MAX) {
        return PAIR_FULL;
    }
    pair_dev *d = &l->dev[l->count++];
    memset(d, 0, sizeof(*d));
    snprintf(d->id, sizeof(d->id), "%s", id);
    memcpy(d->key, key, PAIR_KEY_LEN);
    return PAIR_OK;
}

pair_result pairlist_remove(pair_list *l, const char *id)
{
    int i = find_name(l, id);
    if (i < 0) {
        return PAIR_MISSING;
    }
    memmove(&l->dev[i], &l->dev[i + 1], sizeof(pair_dev) * (size_t)(l->count - i - 1));
    l->count--;
    pairlist_wipe(&l->dev[l->count], sizeof(pair_dev));
    return PAIR_OK;
}

pair_result pairlist_rename(pair_list *l, const char *from, const char *to)
{
    int i = find_name(l, from);
    if (i < 0) {
        return PAIR_MISSING;
    }
    if (!pairlist_name_ok(to)) {
        return PAIR_BADNAME;
    }
    if (strcmp(from, to) == 0) {
        return PAIR_OK;
    }
    if (find_name(l, to) >= 0) {
        return PAIR_TAKEN;
    }
    memset(l->dev[i].id, 0, sizeof(l->dev[i].id));
    snprintf(l->dev[i].id, sizeof(l->dev[i].id), "%s", to);
    return PAIR_OK;
}

bool pairlist_valid(const pair_list *l)
{
    if (l->count > PAIR_MAX) {
        return false;
    }
    for (int i = 0; i < l->count; i++) {
        const pair_dev *d = &l->dev[i];
        if (memchr(d->id, 0, sizeof(d->id)) == NULL || !pairlist_name_ok(d->id)) {
            return false;
        }
        for (int j = 0; j < i; j++) {
            if (strcmp(l->dev[j].id, d->id) == 0) {
                return false;
            }
        }
    }
    return true;
}

void pairlist_sanitise(const uint8_t *id, size_t len, char *out, size_t size)
{
    if (!size) {
        return;
    }
    size_t n = len, o = 0;
    bool cut = len > size - 1;
    if (cut) {
        n = size > 4 ? size - 4 : 0;
    }
    for (size_t i = 0; i < n; i++) {
        uint8_t c = id[i];
        out[o++] = c >= 0x20 && c < 0x7f ? (char)c : '?';
    }
    if (cut && size >= 4) {
        memcpy(out + o, "...", 3);
        o += 3;
    }
    out[o] = 0;
}

void pairlist_wipe(void *p, size_t n)
{
    volatile uint8_t *v = p;
    while (n--) {
        *v++ = 0;
    }
}
