// SPDX-License-Identifier: GPL-3.0-or-later
// The plain parts of HTTP for the web proxy: heads, headers, chunked
// bodies, cookies and form data. Pure C, host tested.
#ifndef HTTPX_H
#define HTTPX_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// What the web proxy calls itself to sites. Wikimedia asks for a name and
// a way to reach whoever runs it, and blocks names that pretend to be a
// browser.
#define HTTPX_USER_AGENT "Pollen/1.0 (https://github.com/roge-rm/pollen; web proxy for old browsers)"

// The length of the head up to and with its blank line (CR LF or LF), or 0
// if it hasn't all come yet.
size_t httpx_head_len(const char *buf, size_t len);

// The status code of "HTTP/1.x NNN text", or -1.
int httpx_status(const char *head, size_t len);

// Drops whole 1xx heads (100 Continue, 103 Early Hints) from the start of
// the len bytes in buf, counting them in *skipped, and keeps buf ending in
// a NUL. Returns the length of the head after them, 0 if it hasn't all
// come yet, or -1 once more than max 1xx heads have come.
long httpx_skip_info(char *buf, size_t *len, int *skipped, int max);

// "METHOD TARGET HTTP/x" at the start of a request head. method gets the
// method, *target points at the target in head.
bool httpx_request_line(const char *head, size_t len, char *method, size_t msize, const char **target,
                        size_t *tlen);

// Walks the header lines after the first line. *pos starts at 0. Name and
// value are trimmed. False at the blank line or the end.
bool httpx_next_header(const char *head, size_t len, size_t *pos, const char **name, size_t *nlen,
                       const char **val, size_t *vlen);

// name is want, case ignored.
bool httpx_is(const char *name, size_t nlen, const char *want);

// A Content-Type value: the type in lower case without parameters, and the
// charset parameter if there is one ("" if not).
void httpx_ctype(const char *v, size_t vlen, char *type, size_t tsize, char *charset, size_t csize);

// Whether a type is a web page the filter should take.
bool httpx_is_html(const char *type);

// A Set-Cookie value with Secure, Domain, Partitioned and SameSite taken
// out, so an old browser keeps it and sends it back over plain HTTP.
// Returns the length; 0 if it didn't fit.
size_t httpx_cookie_clean(const char *v, size_t vlen, char *out, size_t size);

// The name=value at the start of a Set-Cookie value, trimmed.
size_t httpx_cookie_pair(const char *v, size_t vlen, const char **pair);

// Chunked transfer coding, decoded in place.
typedef struct {
    uint8_t state;
    bool digits;
    bool done;      // the last chunk and trailers have come
    bool bad;       // not chunked coding
    uint32_t line;  // trailer line length so far
    uint64_t left;  // data bytes left in this chunk, or its size so far
} httpx_chunk;

void httpx_chunk_init(httpx_chunk *c);
// Takes n raw bytes in buf and leaves the data among them at the start of
// buf. Returns how many data bytes.
size_t httpx_chunk_feed(httpx_chunk *c, uint8_t *buf, size_t n);

// Form data typed on a Windows-1252 page, as UTF-8: each %XX or raw byte
// over 0x7f becomes its character's UTF-8 bytes, percent-encoded. False
// if it doesn't fit.
bool httpx_form_to_utf8(const char *in, size_t len, char *out, size_t size);

// Text for a header line from outside: printable ASCII only, '?' for the
// rest, cut to fit. Returns the length.
size_t httpx_header_safe(const char *v, size_t vlen, char *out, size_t size);

// How long a 429 reply asks to wait, from its Retry-After value (NULL
// if there was none): seconds, or an HTTP date taken against now (Unix
// time; a clock before 2020 counts as not set). 60 when it is missing or
// can't be read, 1 at least, max at most.
int httpx_retry_after(const char *v, size_t vlen, int64_t now, int max);

// Whether a browser's request head asks for the page untouched, with
// "X-Pollen: raw" (name and value in any case). ae gets its Accept-Encoding
// values made safe and joined with ", ", as many whole ones as fit, or
// "identity" if there are none.
bool httpx_request_raw(const char *head, size_t len, char *ae, size_t aesize);

// Whether a redirect to "to" goes back to the browser rather than being
// followed: anything not http(s), and in proxy mode another host, or any
// redirect for a raw request, so the browser knows the page's address.
bool httpx_redirect_out(const char *to, bool proxy, bool raw, bool same_host);

// A request's head to a site up to and with "Connection: close", and the
// Content-Type and Content-Length lines for a POST; no blank line. port
// only goes in Host if given. Returns the length, or -1 if it doesn't fit.
int httpx_request_start(char *out, size_t size, bool post, const char *target, size_t tlen, const char *host,
                        bool given, uint16_t port, const char *ua, const char *accept, const char *enc,
                        size_t blen);

#endif
