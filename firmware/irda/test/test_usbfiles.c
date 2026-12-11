// SPDX-License-Identifier: GPL-3.0-or-later
// Flash drive rules and paths (firmware/s3/main/usbfiles.c).
#include <string.h>
#include "check.h"
#include "usbfiles.h"

static void test_mode(void)
{
    usb_mode m = USB_MODE_DRIVE;
    CHECK(usb_mode_parse("computer", &m));
    CHECK_EQ(m, USB_MODE_COMPUTER);
    CHECK(usb_mode_parse("DRIVE", &m));
    CHECK_EQ(m, USB_MODE_DRIVE);
    m = USB_MODE_COMPUTER;
    CHECK(!usb_mode_parse("host", &m));
    CHECK(!usb_mode_parse("", &m));
    CHECK_EQ(m, USB_MODE_COMPUTER);
    CHECK(strcmp(usb_mode_name(USB_MODE_COMPUTER), "Computer") == 0);
    CHECK(strcmp(usb_mode_name(USB_MODE_DRIVE), "Flash drive") == 0);
    CHECK(strcmp(save_to_name(SAVE_TO_POLLEN), "Pollen") == 0);
    CHECK(strcmp(save_to_name(SAVE_TO_DRIVE), "Drive") == 0);

    // The drive only with all three.
    CHECK(save_to_drive(USB_MODE_DRIVE, SAVE_TO_DRIVE, true));
    CHECK(!save_to_drive(USB_MODE_DRIVE, SAVE_TO_DRIVE, false));
    CHECK(!save_to_drive(USB_MODE_DRIVE, SAVE_TO_POLLEN, true));
    CHECK(!save_to_drive(USB_MODE_COMPUTER, SAVE_TO_DRIVE, true));
}

static void test_paths(void)
{
    CHECK(upath_ok(""));
    CHECK(upath_ok("Games"));
    CHECK(upath_ok("Games/Palm OS/Vexed.prc"));
    CHECK(upath_ok("..hidden"));
    CHECK(upath_ok("a.b"));
    CHECK(!upath_ok(".."));
    CHECK(!upath_ok("."));
    CHECK(!upath_ok("a/../b"));
    CHECK(!upath_ok("a/./b"));
    CHECK(!upath_ok("a/.."));
    CHECK(!upath_ok("/a"));
    CHECK(!upath_ok("a/"));
    CHECK(!upath_ok("a//b"));
    CHECK(!upath_ok("a\\b"));
    CHECK(!upath_ok("a\nb"));

    char out[16];
    CHECK(upath_join(out, sizeof(out), "", "memo.txt"));
    CHECK(strcmp(out, "memo.txt") == 0);
    CHECK(upath_join(out, sizeof(out), "Games", "Vexed"));
    CHECK(strcmp(out, "Games/Vexed") == 0);
    CHECK(!upath_join(out, sizeof(out), "Games", "Vexed12345"));
    CHECK(upath_join(out, sizeof(out), "Games", "Vexed1234"));

    char rel[32] = "Games/Palm/Old";
    CHECK(strcmp(upath_last(rel), "Old") == 0);
    upath_up(rel);
    CHECK(strcmp(rel, "Games/Palm") == 0);
    upath_up(rel);
    CHECK(strcmp(rel, "Games") == 0);
    CHECK(strcmp(upath_last(rel), "Games") == 0);
    upath_up(rel);
    CHECK(strcmp(rel, "") == 0);
    CHECK(strcmp(upath_last(rel), "") == 0);
    upath_up(rel);
    CHECK(strcmp(rel, "") == 0);

    CHECK(upath_numbered(out, sizeof(out), "memo.txt", 2));
    CHECK(strcmp(out, "memo-2.txt") == 0);
    CHECK(upath_numbered(out, sizeof(out), "README", 10));
    CHECK(strcmp(out, "README-10") == 0);
    CHECK(upath_numbered(out, sizeof(out), ".profile", 1));
    CHECK(strcmp(out, ".profile-1") == 0);
    CHECK(upath_numbered(out, sizeof(out), "a.tar.gz", 3));
    CHECK(strcmp(out, "a.tar-3.gz") == 0);
    CHECK(!upath_numbered(out, sizeof(out), "averylongname.prc", 1));

    char temp[32];
    CHECK(upath_copy_temp(temp, sizeof(temp), 0));
    CHECK(strcmp(temp, ".copying-0.part") == 0);
    CHECK(upath_is_copy_temp(temp));
    CHECK(upath_copy_temp(temp, sizeof(temp), 4294967295u));
    CHECK(upath_is_copy_temp(temp));
    CHECK(!upath_copy_temp(temp, 8, 1));
    CHECK(!upath_is_copy_temp(".copying.part"));
    CHECK(!upath_is_copy_temp(".copying-.part"));
    CHECK(!upath_is_copy_temp(".copying-1x.part"));
    CHECK(!upath_is_copy_temp(".copying-1.prc"));
    CHECK(!upath_is_copy_temp("copying-1.part"));
    CHECK(!upath_is_copy_temp(".receiving.part"));
}

static void test_list(void)
{
    CHECK(udrive_hidden(".Trashes"));
    CHECK(udrive_hidden("._Vexed.prc"));
    CHECK(udrive_hidden("System Volume Information"));
    CHECK(udrive_hidden("$Recycle.Bin"));
    CHECK(!udrive_hidden("Vexed.prc"));
    CHECK(!udrive_hidden("Pollen"));

    CHECK(udrive_order(true, "zeta", false, "alpha") < 0);
    CHECK(udrive_order(false, "alpha", true, "zeta") > 0);
    CHECK(udrive_order(false, "alpha", false, "Beta") < 0);
    CHECK(udrive_order(true, "Games", true, "apps") > 0);
    CHECK(udrive_order(false, "memo", false, "memo") == 0);
    CHECK(udrive_order(false, "Memo", false, "memo") != 0);
}

void test_usbfiles(void)
{
    test_mode();
    test_paths();
    test_list();
}
