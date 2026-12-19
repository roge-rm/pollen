// SPDX-License-Identifier: GPL-3.0-or-later
// The web proxy's HTML filter: a streaming tokenizer that turns a modern
// page into plain old HTML a Palm browser can show. Pure C, host tested.
//
// Drops script, style, svg, iframe, canvas, video, audio, template,
// comments and the head except the title, and anything marked hidden.
// Keeps text, links, paragraphs, headings, lists, bold and italic, pre and
// code, blockquote, hr, simple tables (nested ones become line breaks),
// forms, and pictures. With pictures on, an img stays an img whose src
// comes back through Pollen, sized to the picture width when the page
// gives its size; kinds Pollen can't convert (WebP, AVIF, SVG) show their
// "[alt]" text instead. With pictures off, each is an "[alt]" link to the
// picture. Elements with a class or id on the caller's drop lists go too.
// Other blocks such as div become line breaks. Links are resolved against the page and its
// <base> and rewritten for the mode (urlx.h). Text comes out in
// Windows-1252 (charset.h). The output is well formed: every tag it opens
// it closes, which the page splitter relies on.
#ifndef HTMLFILTER_H
#define HTMLFILTER_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "charset.h"
#include "urlx.h"

#define HF_TAG_MAX 4096     // longer tags are cut, and their last attribute dropped
#define HF_TITLE_MAX 120
#define HF_STACK 32
#define HF_PEND_MAX 4096
#define HF_ATTRS 24

typedef void (*hf_out_fn)(void *user, const char *data, size_t n);

typedef struct {
    urlx_mode mode;
    const char *url;        // the page's absolute URL
    cs_kind charset;        // from the Content-Type header, CS_AUTO if none
    hf_out_fn out;
    void *user;
    bool pictures;          // off: "[alt]" links
    int pic_width;          // widest picture sent (picscale.h's pic_fit)
    // Elements with one of these classes or ids are dropped with what is
    // in them. NULL-ended lists, or NULL for none.
    const char *const *drop_class;
    const char *const *drop_id;
} hf_config;

typedef struct {
    uint8_t id;
    bool shown;             // its start tag has gone out
    uint16_t pend;          // where its start tag sits in pend, until shown
} hf_elem;

typedef struct {
    char name[16];
    uint16_t off, len;      // value in the tag buffer
    bool value;
} hf_attr;

// About 24 KB: give it a home in PSRAM on the device.
typedef struct {
    hf_config cfg;
    bool charset_fixed;
    cs_dec dec;
    cs_dec adec;
    // Tokenizer.
    uint8_t state, ret_state;
    char tag[HF_TAG_MAX];
    size_t tag_len;
    bool tag_cut;
    char tq;
    bool after_eq;
    char ent[12];
    size_t ent_len;
    size_t comment_len;
    uint8_t dash;
    char raw_name[16];
    bool raw_text;          // RCDATA (title, textarea) rather than raw (script)
    char raw_buf[16];
    size_t raw_len;
    hf_attr attrs[HF_ATTRS];
    int nattrs;
    // Filter.
    char base[URLX_MAX];
    char title[HF_TITLE_MAX + 1];
    size_t title_len;
    bool in_title, title_done;
    hf_elem stack[HF_STACK];
    int depth;
    char pend[HF_PEND_MAX];
    size_t pend_len;
    bool line_start, space, brk;
    int br_run;
    int pre;
    int table_depth;
    int form_ignored;
    char skip_name[16];
    int skip_depth;
    bool after_link;        // the last thing out was a link's end
    bool in_button;
    char btn_name[64], btn_value[96], btn_text[64];
    size_t btn_len;
    size_t out_bytes;
    // Scratch.
    char u1[URLX_MAX];
    char u2[URLX_MAX * 3 + 16];
    char ob[URLX_MAX * 3 + 512];
} hf;

void hf_init(hf *f, const hf_config *cfg);
void hf_feed(hf *f, const uint8_t *data, size_t n);
// Closes whatever is still open.
void hf_finish(hf *f);
// The page's title in Windows-1252, not escaped; "" if none.
const char *hf_title(const hf *f);

#endif
