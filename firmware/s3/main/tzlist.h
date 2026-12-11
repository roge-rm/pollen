// SPDX-License-Identifier: GPL-3.0-or-later
// The time zones offered on the screen and the web pages, each a name, a
// short name for the settings list and its POSIX TZ string. Pure, host
// tested.
#ifndef TZLIST_H
#define TZLIST_H

typedef struct {
    const char *name;
    const char *short_name;      // at most 9 characters
    const char *posix;
} tz_zone;

extern const tz_zone tz_zones[];
extern const int tz_zone_count;

// The first zone with this POSIX string, or -1.
int tz_find(const char *posix);
// Its short name, or "Custom" for a string not in the list.
const char *tz_short(const char *posix);

#endif
