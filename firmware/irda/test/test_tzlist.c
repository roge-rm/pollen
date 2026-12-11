// SPDX-License-Identifier: GPL-3.0-or-later
// The time zone list from firmware/s3/main/tzlist.c, and each POSIX string
// checked through the host's own TZ rules.
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "check.h"
#include "tzlist.h"
#include "uimodel.h"

#define STR_EQ(a, b) CHECK(strcmp((a), (b)) == 0)

// The zone's UTC offset in minutes at t.
static long offset_at(const char *posix, time_t t)
{
    setenv("TZ", posix, 1);
    tzset();
    struct tm tm;
    localtime_r(&t, &tm);
    return tm.tm_gmtoff / 60;
}

static time_t utc(int y, int mo, int d, int h, int mi)
{
    struct tm tm = {0};
    tm.tm_year = y - 1900;
    tm.tm_mon = mo - 1;
    tm.tm_mday = d;
    tm.tm_hour = h;
    tm.tm_min = mi;
    return timegm(&tm);
}

static void test_lookup(void)
{
    CHECK_EQ(tz_zone_count, 20);
    for (int i = 0; i < tz_zone_count; i++) {
        CHECK(strlen(tz_zones[i].short_name) <= 9);
        CHECK(strlen(tz_zones[i].posix) <= 63);
        CHECK(strchr(tz_zones[i].posix, ' ') == NULL);
    }
    CHECK_EQ(tz_find("MST7MDT,M3.2.0,M11.1.0"), 5);
    STR_EQ(tz_short("MST7MDT,M3.2.0,M11.1.0"), "Mountain");
    // Arizona shares MST7; the first one wins.
    CHECK_EQ(tz_find("MST7"), 6);
    STR_EQ(tz_zones[tz_find("MST7")].name, "Mountain, no DST");
    STR_EQ(tz_short("MST7"), "MST");
    STR_EQ(tz_short("UTC0"), "UTC");
    STR_EQ(tz_short("NST3:30NDT,M3.2.0,M11.1.0"), "Nfld");
    STR_EQ(tz_short("NZST-12NZDT,M9.5.0,M4.1.0/3"), "NZ");
    // Not in the list.
    CHECK_EQ(tz_find("EST5"), -1);
    STR_EQ(tz_short("EST5"), "Custom");
    STR_EQ(tz_short(""), "Custom");
    CHECK_EQ(tz_find("utc0"), -1);
}

static void test_offsets(void)
{
    // Winter and summer offsets in minutes, mid January and mid July 2026.
    static const struct {
        const char *name;
        long jan, jul;
    } want[] = {
        {"Newfoundland", -210, -150}, {"Atlantic", -240, -180}, {"Eastern", -300, -240},
        {"Central", -360, -300}, {"Saskatchewan", -360, -360}, {"Mountain", -420, -360},
        {"Mountain, no DST", -420, -420}, {"Arizona", -420, -420}, {"Pacific", -480, -420},
        {"Alaska", -540, -480}, {"Hawaii", -600, -600}, {"UTC", 0, 0}, {"UK", 0, 60},
        {"Central Europe", 60, 120}, {"Eastern Europe", 120, 180}, {"India", 330, 330},
        {"China", 480, 480}, {"Japan", 540, 540}, {"Sydney", 660, 600},
        {"New Zealand", 780, 720},
    };
    CHECK_EQ((int)(sizeof(want) / sizeof(want[0])), tz_zone_count);
    time_t jan = utc(2026, 1, 15, 12, 0), jul = utc(2026, 7, 15, 12, 0);
    for (int i = 0; i < tz_zone_count; i++) {
        STR_EQ(tz_zones[i].name, want[i].name);
        CHECK_EQ(offset_at(tz_zones[i].posix, jan), want[i].jan);
        CHECK_EQ(offset_at(tz_zones[i].posix, jul), want[i].jul);
    }
    // The changes in 2026: North America 2 a.m. local on Mar 8 and Nov 1.
    const char *et = tz_zones[2].posix;
    CHECK_EQ(offset_at(et, utc(2026, 3, 8, 6, 59)), -300);
    CHECK_EQ(offset_at(et, utc(2026, 3, 8, 7, 0)), -240);
    CHECK_EQ(offset_at(et, utc(2026, 11, 1, 5, 59)), -240);
    CHECK_EQ(offset_at(et, utc(2026, 11, 1, 6, 0)), -300);
    // Europe at 01:00 UTC on Mar 29 and Oct 25.
    const char *uk = tz_zones[12].posix, *cet = tz_zones[13].posix, *eet = tz_zones[14].posix;
    CHECK_EQ(offset_at(uk, utc(2026, 3, 29, 0, 59)), 0);
    CHECK_EQ(offset_at(uk, utc(2026, 3, 29, 1, 0)), 60);
    CHECK_EQ(offset_at(cet, utc(2026, 3, 29, 1, 0)), 120);
    CHECK_EQ(offset_at(eet, utc(2026, 3, 29, 0, 59)), 120);
    CHECK_EQ(offset_at(eet, utc(2026, 3, 29, 1, 0)), 180);
    CHECK_EQ(offset_at(cet, utc(2026, 10, 25, 0, 59)), 120);
    CHECK_EQ(offset_at(cet, utc(2026, 10, 25, 1, 0)), 60);
    // Sydney 3 a.m. daylight on Apr 5, 2 a.m. standard on Oct 4.
    const char *syd = tz_zones[18].posix;
    CHECK_EQ(offset_at(syd, utc(2026, 4, 4, 15, 59)), 660);
    CHECK_EQ(offset_at(syd, utc(2026, 4, 4, 16, 0)), 600);
    CHECK_EQ(offset_at(syd, utc(2026, 10, 3, 15, 59)), 600);
    CHECK_EQ(offset_at(syd, utc(2026, 10, 3, 16, 0)), 660);
    // New Zealand 3 a.m. daylight on Apr 5, 2 a.m. standard on Sep 27.
    const char *nz = tz_zones[19].posix;
    CHECK_EQ(offset_at(nz, utc(2026, 4, 4, 13, 59)), 780);
    CHECK_EQ(offset_at(nz, utc(2026, 4, 4, 14, 0)), 720);
    CHECK_EQ(offset_at(nz, utc(2026, 9, 26, 13, 59)), 720);
    CHECK_EQ(offset_at(nz, utc(2026, 9, 26, 14, 0)), 780);
}

// Local fields to epoch through mktime under a zone.
static void test_dt_epoch(void)
{
    ui_dt d = {2026, 7, 1, 12, 0, 0};
    setenv("TZ", tz_zones[5].posix, 1);     // Mountain, MDT in July
    tzset();
    CHECK_EQ(ui_dt_to_epoch(&d), utc(2026, 7, 1, 18, 0));
    d.month = 1;
    CHECK_EQ(ui_dt_to_epoch(&d), utc(2026, 1, 1, 19, 0));
    setenv("TZ", "MST7", 1);
    tzset();
    d.month = 7;
    CHECK_EQ(ui_dt_to_epoch(&d), utc(2026, 7, 1, 19, 0));
    setenv("TZ", tz_zones[15].posix, 1);    // India, half an hour
    tzset();
    d = (ui_dt){2026, 12, 10, 0, 15, 0};
    CHECK_EQ(ui_dt_to_epoch(&d), utc(2026, 12, 9, 18, 45));
    setenv("TZ", "UTC0", 1);
    tzset();
    d = (ui_dt){2028, 2, 29, 23, 59, 0};
    CHECK_EQ(ui_dt_to_epoch(&d), utc(2028, 2, 29, 23, 59));
    unsetenv("TZ");
    tzset();
}

void test_tzlist(void)
{
    test_lookup();
    test_offsets();
    test_dt_epoch();
}
