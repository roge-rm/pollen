// SPDX-License-Identifier: GPL-3.0-or-later
// The pure parts of the web pages: HTML escaping, URL encoding and
// decoding, form fields, file name checks, the password rules, Basic auth
// and a streaming multipart/form-data parser. Plain C, tested on the host.
#ifndef WEBFORM_H
#define WEBFORM_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define WEB_USER "pollen"
#define WEB_PASS_MIN 4
#define WEB_PASS_MAX 64

// Copies in to out with & < > " ' as entities. Cut at a whole entity or
// UTF-8 character if it doesn't fit. Returns the length written.
size_t web_escape(const char *in, char *out, size_t size);
// Percent-encodes in for a query value: letters, digits and -_.~ stay.
// Cut at a whole %XX if it doesn't fit. Returns the length written.
size_t web_url_encode(const char *in, char *out, size_t size);
// Decodes len bytes of a query or form value: %XX, and + as a space. False
// for a bad %, a NUL, or a result that doesn't fit in size (with its NUL).
bool web_url_decode(const char *in, size_t len, char *out, size_t size);
// Finds key in a query or urlencoded form body ("a=1&b=2") and decodes its
// value into out. False if it's missing or won't decode or fit.
bool web_form_get(const char *form, const char *key, char *out, size_t size);

// A plain file name: not empty, at most 255 bytes, no / \ or control
// characters, and not . or .. (nor anything starting with a dot, which
// are Pollen's own temp files).
bool web_name_ok(const char *name);
// A browser's upload file name made safe for the drive: anything up to the
// last / or \ goes (some send the whole path), then fat_safe_name's rules,
// at most max_units UTF-16 units. False if nothing usable is left.
bool web_upload_name(const char *filename, char *out, size_t size, size_t max_units);

// A web password: WEB_PASS_MIN to WEB_PASS_MAX printable ASCII characters.
bool web_pass_valid(const char *pass);
// Compares two strings in time that depends only on their lengths.
bool web_same(const char *a, const char *b);
// An Authorization header value ("Basic base64(user:pass)") with this user
// and password.
bool web_basic_auth(const char *header, const char *user, const char *pass);

// A Host header that names Pollen: 192.168.250.1, 192.168.251.1,
// pollen.local or station_ip (if not empty), each with an optional :80.
// Anything else is refused, against DNS rebinding.
bool web_host_ok(const char *host, const char *station_ip);

// multipart/form-data, fed as it arrives. Each part's data goes to
// part_data in pieces, never held whole. Any callback can return false to
// stop with WEB_MP_ERROR.
typedef struct {
    // filename is NULL for a plain field, "" for a file field with no file.
    bool (*part_begin)(void *user, const char *field, const char *filename);
    bool (*part_data)(void *user, const uint8_t *data, size_t n);
    bool (*part_end)(void *user);
} web_mp_ops;

#define WEB_MP_BOUNDARY_MAX 70
#define WEB_MP_HEADER_MAX 1024
#define WEB_MP_FIELD_MAX 32
#define WEB_MP_FILENAME_MAX 512

typedef enum {
    WEB_MP_MORE,        // wants more
    WEB_MP_DONE,        // the closing boundary has been seen
    WEB_MP_ERROR,
} web_mp_result;

typedef struct {
    const web_mp_ops *ops;
    void *user;
    char delim[WEB_MP_BOUNDARY_MAX + 5];    // CR LF - - boundary
    size_t dlen;
    int state;
    size_t match;                           // delimiter bytes matched so far
    bool in_part;
    char hdr[WEB_MP_HEADER_MAX];
    size_t hlen;
    char field[WEB_MP_FIELD_MAX];
    char filename[WEB_MP_FILENAME_MAX];
} web_mp;

// From the request's Content-Type. False if it isn't multipart/form-data
// with a usable boundary.
bool web_mp_init(web_mp *m, const char *content_type, const web_mp_ops *ops, void *user);
web_mp_result web_mp_feed(web_mp *m, const uint8_t *data, size_t n);

#endif
