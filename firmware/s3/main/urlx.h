// SPDX-License-Identifier: GPL-3.0-or-later
// URLs for the web proxy: splitting, resolving a link against its page
// (RFC 3986) and rewriting links so they come back through Pollen. Pure C,
// host tested.
#ifndef URLX_H
#define URLX_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define URLX_MAX 2048
#define URLX_HOST_MAX 253

// The pieces of a URL, as offsets into it. query and frag include their
// '?' and '#'; lengths are 0 when absent.
typedef struct {
    size_t scheme_len;
    bool authority;         // "//" was there
    size_t host_off, host_len;
    int port;               // -1 if none
    size_t path_off, path_len;
    size_t query_off, query_len;
    size_t frag_off, frag_len;
} urlx_parts;

void urlx_split(const char *s, urlx_parts *p);

// What a link attribute holds, made usable: spaces and control characters
// trimmed from the ends, tabs and line breaks taken out, backslashes made
// slashes, and spaces, quotes, angle brackets and bytes over 0x7e
// percent-encoded. False if it doesn't fit.
bool urlx_clean(const char *in, size_t len, char *out, size_t size);

// ref (cleaned here) resolved against an absolute base, with "." and ".."
// taken out and the scheme and host in lower case. False if base isn't
// absolute or the result doesn't fit.
bool urlx_resolve(const char *base, const char *ref, char *out, size_t size);

// For a request: an absolute http or https URL's host, port (the scheme's
// own when none is given) and target (path and query, no fragment, "/" if
// empty). *target points into abs, or at "/". False for other URLs.
bool urlx_target(const char *abs, bool *https, char host[URLX_HOST_MAX + 1], uint16_t *port, bool *port_given,
                 const char **target, size_t *target_len);

typedef enum {
    URLX_PROXY,     // the browser uses Pollen as its proxy
    URLX_GO,        // pages through http://192.168.250.1/go
} urlx_mode;

// An absolute URL as the PDA should get it. Proxy: https becomes http
// (the proxy tries HTTPS first anyway); with a port other than 443 the
// host also gets URLX_TLS_MARK, so the proxy knows to use HTTPS. Go: http and https become
// "/go?u=ENCODED", with the fragment kept after it. Other schemes such as
// mailto pass unchanged; javascript, data, vbscript, about and blob give
// false, as does a result that doesn't fit.
bool urlx_rewrite(const char *abs, urlx_mode mode, char *out, size_t size);

// Added to the host by urlx_rewrite for an https URL on its own port.
#define URLX_TLS_MARK ".https"

// A URL with URLX_TLS_MARK on its host and a port, back as the https URL
// it stands for. False, out untouched, if it has no mark or doesn't fit.
bool urlx_unmark(const char *in, char *out, size_t size);

// Percent-encodes what can't stand in a query value: % & # + space,
// quotes, angle brackets, controls and bytes over 0x7e. False if it
// doesn't fit.
bool urlx_qenc(const char *in, size_t len, char *out, size_t size);

// Same host name, case ignored.
bool urlx_same_host(const char *a, const char *b);

// What someone typed in the URL box: trimmed, with "http://" added when
// there's no scheme. False if empty or too long.
bool urlx_from_user(const char *in, char *out, size_t size);

#endif
