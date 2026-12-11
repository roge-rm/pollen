// SPDX-License-Identifier: GPL-3.0-or-later
// See tzlist.h. DST rules as of 2026: North America second Sunday in March
// to first Sunday in November, the EU last Sunday in March to last Sunday
// in October at 01:00 UTC, Sydney first Sunday in October to first Sunday
// in April, New Zealand last Sunday in September to first Sunday in April.
#include "tzlist.h"
#include <string.h>

const tz_zone tz_zones[] = {
    {"Newfoundland", "Nfld", "NST3:30NDT,M3.2.0,M11.1.0"},
    {"Atlantic", "Atlantic", "AST4ADT,M3.2.0,M11.1.0"},
    {"Eastern", "Eastern", "EST5EDT,M3.2.0,M11.1.0"},
    {"Central", "Central", "CST6CDT,M3.2.0,M11.1.0"},
    {"Saskatchewan", "Sask", "CST6"},
    {"Mountain", "Mountain", "MST7MDT,M3.2.0,M11.1.0"},
    // Arizona has the same string, so a saved MST7 shows as this one.
    {"Mountain, no DST", "MST", "MST7"},
    {"Arizona", "MST", "MST7"},
    {"Pacific", "Pacific", "PST8PDT,M3.2.0,M11.1.0"},
    {"Alaska", "Alaska", "AKST9AKDT,M3.2.0,M11.1.0"},
    {"Hawaii", "Hawaii", "HST10"},
    {"UTC", "UTC", "UTC0"},
    {"UK", "UK", "GMT0BST,M3.5.0/1,M10.5.0"},
    {"Central Europe", "CET", "CET-1CEST,M3.5.0,M10.5.0/3"},
    {"Eastern Europe", "EET", "EET-2EEST,M3.5.0/3,M10.5.0/4"},
    {"India", "India", "IST-5:30"},
    {"China", "China", "CST-8"},
    {"Japan", "Japan", "JST-9"},
    {"Sydney", "Sydney", "AEST-10AEDT,M10.1.0,M4.1.0/3"},
    {"New Zealand", "NZ", "NZST-12NZDT,M9.5.0,M4.1.0/3"},
};
const int tz_zone_count = sizeof(tz_zones) / sizeof(tz_zones[0]);

int tz_find(const char *posix)
{
    for (int i = 0; i < tz_zone_count; i++) {
        if (strcmp(tz_zones[i].posix, posix) == 0) {
            return i;
        }
    }
    return -1;
}

const char *tz_short(const char *posix)
{
    int i = tz_find(posix);
    return i < 0 ? "Custom" : tz_zones[i].short_name;
}
