// SPDX-License-Identifier: GPL-3.0-or-later
// See usbfiles.h.
#include "usbfiles.h"
#include <stdio.h>
#include <string.h>
#include <strings.h>

const char *usb_mode_name(int mode)
{
    return mode == USB_MODE_DRIVE ? "Flash drive" : "Computer";
}

bool usb_mode_parse(const char *s, usb_mode *mode)
{
    if (strcasecmp(s, "computer") == 0) {
        *mode = USB_MODE_COMPUTER;
        return true;
    }
    if (strcasecmp(s, "drive") == 0) {
        *mode = USB_MODE_DRIVE;
        return true;
    }
    return false;
}

const char *save_to_name(int save_to)
{
    return save_to == SAVE_TO_DRIVE ? "Drive" : "Pollen";
}

bool save_to_drive(int mode, int save_to, bool mounted)
{
    return mode == USB_MODE_DRIVE && save_to == SAVE_TO_DRIVE && mounted;
}

bool upath_ok(const char *rel)
{
    const char *p = rel;
    if (!*p) {
        return true;
    }
    for (;;) {
        size_t n = strcspn(p, "/");
        if (n == 0 || (n == 1 && p[0] == '.') || (n == 2 && p[0] == '.' && p[1] == '.')) {
            return false;
        }
        for (size_t i = 0; i < n; i++) {
            unsigned char c = (unsigned char)p[i];
            if (c < 0x20 || c == 0x7f || c == '\\') {
                return false;
            }
        }
        if (!p[n]) {
            return true;
        }
        p += n + 1;
    }
}

bool upath_join(char *out, size_t size, const char *dir, const char *name)
{
    int n = dir[0] ? snprintf(out, size, "%s/%s", dir, name) : snprintf(out, size, "%s", name);
    return n >= 0 && (size_t)n < size;
}

void upath_up(char *rel)
{
    char *slash = strrchr(rel, '/');
    if (slash) {
        *slash = 0;
    } else {
        rel[0] = 0;
    }
}

const char *upath_last(const char *rel)
{
    const char *slash = strrchr(rel, '/');
    return slash ? slash + 1 : rel;
}

bool upath_numbered(char *out, size_t size, const char *name, int n)
{
    const char *dot = strrchr(name, '.');
    size_t base = dot && dot != name ? (size_t)(dot - name) : strlen(name);
    int r = snprintf(out, size, "%.*s-%d%s", (int)base, name, n, name + base);
    return r >= 0 && (size_t)r < size;
}

bool upath_copy_temp(char *out, size_t size, unsigned n)
{
    int r = snprintf(out, size, ".copying-%u.part", n);
    return r >= 0 && (size_t)r < size;
}

bool upath_is_copy_temp(const char *name)
{
    size_t len = strlen(name);
    if (strncmp(name, ".copying-", 9) != 0 || len < 15 || strcmp(name + len - 5, ".part") != 0) {
        return false;
    }
    for (size_t i = 9; i < len - 5; i++) {
        if (name[i] < '0' || name[i] > '9') {
            return false;
        }
    }
    return true;
}

bool udrive_hidden(const char *name)
{
    return name[0] == '.' || strcasecmp(name, "System Volume Information") == 0 ||
           strcasecmp(name, "$RECYCLE.BIN") == 0;
}

int udrive_order(bool a_dir, const char *a, bool b_dir, const char *b)
{
    if (a_dir != b_dir) {
        return a_dir ? -1 : 1;
    }
    int c = strcasecmp(a, b);
    return c ? c : strcmp(a, b);
}
