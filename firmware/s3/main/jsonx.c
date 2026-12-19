// SPDX-License-Identifier: GPL-3.0-or-later
// See jsonx.h.
#include "jsonx.h"
#include <string.h>

enum {
    S_VALUE,        // a value comes next
    S_VALUE_OR_END, // just after '[': a value or ']'
    S_KEY,          // after ',' in an object: a key
    S_KEY_OR_END,   // just after '{': a key or '}'
    S_COLON,
    S_AFTER,        // after a value: ',' or the container's end
    S_STR,
    S_ESC,
    S_HEX,
    S_NUM,
    S_LIT,
    S_DONE,         // the top value has ended; only spaces may follow
};

void jx_init(jx *j, jx_fn fn, void *user)
{
    memset(j, 0, sizeof(*j));
    j->fn = fn;
    j->user = user;
    j->state = S_VALUE;
}

static bool fail(jx *j)
{
    j->err = true;
    return false;
}

static void emit(jx *j, jx_event ev, const char *val, size_t len)
{
    if (j->fn && !j->stop) {
        j->fn(j->user, j, ev, val, len);
    }
}

static bool is_space(uint8_t c)
{
    return c == ' ' || c == '\t' || c == '\n' || c == '\r';
}

// A piece of a string value so far goes out.
static void flush_part(jx *j)
{
    j->val[j->vlen] = 0;
    emit(j, JX_STR_PART, j->val, j->vlen);
    j->vlen = 0;
}

static void put_byte(jx *j, uint8_t c)
{
    if (j->in_key) {
        if (j->klen < JX_KEY_MAX) {
            j->key[j->klen++] = (char)c;
        }
        return;
    }
    // A piece ends before a character's first byte once fewer than 4
    // bytes are left, so it ends on a whole character.
    bool cont = (c & 0xc0) == 0x80;
    if ((j->vlen >= JX_VAL_MAX - 4 && !cont) || j->vlen >= JX_VAL_MAX) {
        flush_part(j);
    }
    j->val[j->vlen++] = (char)c;
}

static void put_cp(jx *j, uint32_t cp)
{
    uint8_t b[4];
    int n;
    if (cp == 0 || (cp >= 0xd800 && cp <= 0xdfff) || cp > 0x10ffff) {
        cp = 0xfffd;
    }
    if (cp < 0x80) {
        b[0] = (uint8_t)cp;
        n = 1;
    } else if (cp < 0x800) {
        b[0] = (uint8_t)(0xc0 | (cp >> 6));
        b[1] = (uint8_t)(0x80 | (cp & 0x3f));
        n = 2;
    } else if (cp < 0x10000) {
        b[0] = (uint8_t)(0xe0 | (cp >> 12));
        b[1] = (uint8_t)(0x80 | ((cp >> 6) & 0x3f));
        b[2] = (uint8_t)(0x80 | (cp & 0x3f));
        n = 3;
    } else {
        b[0] = (uint8_t)(0xf0 | (cp >> 18));
        b[1] = (uint8_t)(0x80 | ((cp >> 12) & 0x3f));
        b[2] = (uint8_t)(0x80 | ((cp >> 6) & 0x3f));
        b[3] = (uint8_t)(0x80 | (cp & 0x3f));
        n = 4;
    }
    for (int i = 0; i < n; i++) {
        put_byte(j, b[i]);
    }
}

// A high surrogate with no low half after it.
static void drop_hi(jx *j)
{
    if (j->hi) {
        j->hi = 0;
        put_cp(j, 0xfffd);
    }
}

static void got_cp(jx *j, uint32_t cp)
{
    if (j->hi) {
        if (cp >= 0xdc00 && cp <= 0xdfff) {
            uint32_t full = 0x10000 + ((j->hi - 0xd800) << 10) + (cp - 0xdc00);
            j->hi = 0;
            put_cp(j, full);
            return;
        }
        drop_hi(j);
    }
    if (cp >= 0xd800 && cp <= 0xdbff) {
        j->hi = cp;
    } else {
        put_cp(j, cp);
    }
}

// After a value inside a container, or at the top.
static void after_value(jx *j)
{
    j->state = j->depth ? S_AFTER : S_DONE;
    if (!j->depth) {
        j->done = true;
    }
}

static bool push(jx *j, bool arr)
{
    if (j->depth >= JX_DEPTH) {
        return fail(j);
    }
    jx_level *l = &j->lv[j->depth++];
    l->arr = arr;
    l->index = 0;
    l->key[0] = 0;
    return true;
}

static bool pop(jx *j, bool arr)
{
    if (!j->depth || j->lv[j->depth - 1].arr != arr) {
        return fail(j);
    }
    j->depth--;
    emit(j, arr ? JX_ARR_END : JX_OBJ_END, "", 0);
    after_value(j);
    return true;
}

static bool num_ok(const char *s, size_t n)
{
    size_t i = 0;
    if (i < n && s[i] == '-') {
        i++;
    }
    if (i >= n) {
        return false;
    }
    if (s[i] == '0') {
        i++;
    } else if (s[i] >= '1' && s[i] <= '9') {
        while (i < n && s[i] >= '0' && s[i] <= '9') {
            i++;
        }
    } else {
        return false;
    }
    if (i < n && s[i] == '.') {
        i++;
        size_t d = i;
        while (i < n && s[i] >= '0' && s[i] <= '9') {
            i++;
        }
        if (i == d) {
            return false;
        }
    }
    if (i < n && (s[i] == 'e' || s[i] == 'E')) {
        i++;
        if (i < n && (s[i] == '+' || s[i] == '-')) {
            i++;
        }
        size_t d = i;
        while (i < n && s[i] >= '0' && s[i] <= '9') {
            i++;
        }
        if (i == d) {
            return false;
        }
    }
    return i == n;
}

static bool end_num(jx *j)
{
    if (!num_ok(j->val, j->vlen)) {
        return fail(j);
    }
    j->val[j->vlen] = 0;
    emit(j, JX_NUM, j->val, j->vlen);
    j->vlen = 0;
    after_value(j);
    return true;
}

// The start of a value. False if c can't start one.
static bool start_value(jx *j, uint8_t c)
{
    switch (c) {
    case '{':
        emit(j, JX_OBJ, "", 0);
        if (!push(j, false)) {
            return false;
        }
        j->state = S_KEY_OR_END;
        return true;
    case '[':
        emit(j, JX_ARR, "", 0);
        if (!push(j, true)) {
            return false;
        }
        j->state = S_VALUE_OR_END;
        return true;
    case '"':
        j->in_key = false;
        j->vlen = 0;
        j->hi = 0;
        j->state = S_STR;
        return true;
    case 't':
        j->lit_word = "true";
        break;
    case 'f':
        j->lit_word = "false";
        break;
    case 'n':
        j->lit_word = "null";
        break;
    default:
        if (c == '-' || (c >= '0' && c <= '9')) {
            j->vlen = 0;
            j->val[j->vlen++] = (char)c;
            j->state = S_NUM;
            return true;
        }
        return fail(j);
    }
    j->lit = 1;
    j->state = S_LIT;
    return true;
}

static bool end_string(jx *j)
{
    drop_hi(j);
    if (j->in_key) {
        j->key[j->klen] = 0;
        memcpy(j->lv[j->depth - 1].key, j->key, j->klen + 1);
        j->state = S_COLON;
        return true;
    }
    j->val[j->vlen] = 0;
    emit(j, JX_STR, j->val, j->vlen);
    j->vlen = 0;
    after_value(j);
    return true;
}

static int hex_val(uint8_t c)
{
    if (c >= '0' && c <= '9') {
        return c - '0';
    }
    if (c >= 'a' && c <= 'f') {
        return c - 'a' + 10;
    }
    if (c >= 'A' && c <= 'F') {
        return c - 'A' + 10;
    }
    return -1;
}

// One byte. False on bad input.
static bool step(jx *j, uint8_t c)
{
    switch (j->state) {
    case S_VALUE:
        return is_space(c) || start_value(j, c);
    case S_VALUE_OR_END:
        if (is_space(c)) {
            return true;
        }
        if (c == ']') {
            return pop(j, true);
        }
        return start_value(j, c);
    case S_KEY:
    case S_KEY_OR_END:
        if (is_space(c)) {
            return true;
        }
        if (c == '}' && j->state == S_KEY_OR_END) {
            return pop(j, false);
        }
        if (c != '"') {
            return fail(j);
        }
        j->in_key = true;
        j->klen = 0;
        j->hi = 0;
        j->state = S_STR;
        return true;
    case S_COLON:
        if (is_space(c)) {
            return true;
        }
        if (c != ':') {
            return fail(j);
        }
        j->state = S_VALUE;
        return true;
    case S_AFTER: {
        if (is_space(c)) {
            return true;
        }
        jx_level *l = &j->lv[j->depth - 1];
        if (c == ',') {
            if (l->arr) {
                l->index++;
                j->state = S_VALUE;
            } else {
                j->state = S_KEY;
            }
            return true;
        }
        if (c == ']' || c == '}') {
            return pop(j, c == ']');
        }
        return fail(j);
    }
    case S_STR:
        if (c == '"') {
            return end_string(j);
        }
        if (c == '\\') {
            j->state = S_ESC;
            return true;
        }
        if (c < 0x20) {
            return fail(j);
        }
        drop_hi(j);
        put_byte(j, c);
        return true;
    case S_ESC: {
        if (c == 'u') {
            j->u = 0;
            j->hex = 0;
            j->state = S_HEX;
            return true;
        }
        static const char from[] = "\"\\/bfnrt";
        static const char to[] = "\"\\/\b\f\n\r\t";
        const char *p = memchr(from, c, sizeof(from) - 1);
        if (!p || !c) {
            return fail(j);
        }
        drop_hi(j);
        put_byte(j, (uint8_t)to[p - from]);
        j->state = S_STR;
        return true;
    }
    case S_HEX: {
        int v = hex_val(c);
        if (v < 0) {
            return fail(j);
        }
        j->u = (j->u << 4) | (uint32_t)v;
        if (++j->hex == 4) {
            got_cp(j, j->u);
            j->state = S_STR;
        }
        return true;
    }
    case S_NUM:
        if ((c >= '0' && c <= '9') || c == '.' || c == 'e' || c == 'E' || c == '+' || c == '-') {
            if (j->vlen >= JX_VAL_MAX) {
                return fail(j);
            }
            j->val[j->vlen++] = (char)c;
            return true;
        }
        // The number ends here; c belongs to what follows.
        return end_num(j) && step(j, c);
    case S_LIT:
        if (c != (uint8_t)j->lit_word[j->lit]) {
            return fail(j);
        }
        if (!j->lit_word[++j->lit]) {
            emit(j, j->lit_word[0] == 't' ? JX_TRUE : j->lit_word[0] == 'f' ? JX_FALSE : JX_NULL, j->lit_word,
                 strlen(j->lit_word));
            after_value(j);
        }
        return true;
    case S_DONE:
        return is_space(c) || fail(j);
    }
    return fail(j);
}

bool jx_feed(jx *j, const uint8_t *data, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        if (j->err || j->stop) {
            return false;
        }
        if (!step(j, data[i])) {
            return false;
        }
        j->pos++;
    }
    return !j->err && !j->stop;
}

bool jx_finish(jx *j)
{
    if (j->err) {
        return false;
    }
    // A number at the top has nothing after it to end it.
    if (j->state == S_NUM && !j->depth && !end_num(j)) {
        return false;
    }
    return j->done && j->state == S_DONE;
}

bool jx_match(const jx *j, const char *pattern)
{
    int level = 0;
    const char *p = pattern;
    if (!*p) {
        return j->depth == 0;
    }
    for (;;) {
        size_t n = strcspn(p, ".");
        if (level >= j->depth) {
            return false;
        }
        const jx_level *l = &j->lv[level];
        if (!(n == 1 && *p == '*')) {
            if (l->arr) {
                uint32_t v = 0;
                if (!n || n > 9) {
                    return false;
                }
                for (size_t i = 0; i < n; i++) {
                    if (p[i] < '0' || p[i] > '9') {
                        return false;
                    }
                    v = v * 10 + (uint32_t)(p[i] - '0');
                }
                if (v != l->index) {
                    return false;
                }
            } else if (strlen(l->key) != n || memcmp(l->key, p, n)) {
                return false;
            }
        }
        level++;
        p += n;
        if (!*p) {
            break;
        }
        p++;
    }
    return level == j->depth;
}
