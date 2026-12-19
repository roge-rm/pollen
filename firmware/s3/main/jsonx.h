// SPDX-License-Identifier: GPL-3.0-or-later
// A streaming JSON reader for the Wikipedia API's replies: fed in chunks
// of any size, it calls back with each value and where it sits, so a reply
// never has to be in memory whole. Strings come out as UTF-8 with their
// escapes undone (\uXXXX and surrogate pairs included); a long string comes
// in pieces of at most JX_VAL_MAX bytes, each ending on a whole UTF-8
// character. Pure C, host tested.
#ifndef JSONX_H
#define JSONX_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define JX_DEPTH 16     // deeper replies are an error
#define JX_KEY_MAX 40   // longer keys are cut
#define JX_VAL_MAX 512  // string pieces, and the longest number

typedef enum {
    JX_STR,         // a string, or the last piece of a long one
    JX_STR_PART,    // a piece of a long string, more to come
    JX_NUM,         // the number's text
    JX_TRUE,
    JX_FALSE,
    JX_NULL,
    JX_OBJ,         // an object starts
    JX_OBJ_END,
    JX_ARR,         // an array starts
    JX_ARR_END,
} jx_event;

typedef struct jx jx;

// val is NUL terminated; len doesn't count the NUL. The path (jx_match)
// leads to the value, for the ends of objects and arrays too.
typedef void (*jx_fn)(void *user, jx *j, jx_event ev, const char *val, size_t len);

typedef struct {
    bool arr;
    uint32_t index;             // in an array: the element's index
    char key[JX_KEY_MAX + 1];   // in an object: the value's key
} jx_level;

struct jx {
    jx_fn fn;
    void *user;
    jx_level lv[JX_DEPTH];
    int depth;                  // containers open
    uint8_t state;
    bool in_key;
    bool err;
    bool stop;                  // set by the callback to stop reading
    bool done;                  // a whole value has come
    uint32_t hi;                // a high surrogate waiting for its low half
    uint32_t u;
    uint8_t hex;
    uint8_t lit;                // characters of true, false or null matched
    const char *lit_word;
    size_t pos;                 // bytes taken, for errors
    size_t klen;
    char val[JX_VAL_MAX + 8];
    size_t vlen;
    char key[JX_KEY_MAX + 1];
};

void jx_init(jx *j, jx_fn fn, void *user);
// False once the input is bad or the callback has stopped it.
bool jx_feed(jx *j, const uint8_t *data, size_t n);
// After the last chunk: true if a whole value came and nothing was wrong.
bool jx_finish(jx *j);

// Whether the path to the current value is pattern: keys and array
// indexes separated by dots, "*" for any key or index. "" is the top.
// For example "news.*.story" or "query.pages.0.title".
bool jx_match(const jx *j, const char *pattern);

#endif
