// SPDX-License-Identifier: GPL-3.0-or-later
// Small icons for the screen, from firmware/s3/preview/mkgfx.py. Most are
// 8x8; the IR waves and the battery are wider, the arrows 5x3 and 5x5.
#ifndef GFX_ICONS_H
#define GFX_ICONS_H

#include "gfx.h"

// Wi-Fi signal, 0 (none) to 4 bars.
extern const gfx_icon *const icon_wifi[5];
extern const gfx_icon icon_wifi_0, icon_wifi_1, icon_wifi_2, icon_wifi_3, icon_wifi_4;
// IR link, and IR active as three frames of waves (12x8).
extern const gfx_icon icon_ir;
extern const gfx_icon *const icon_ir_wave[3];
extern const gfx_icon icon_ir_wave_0, icon_ir_wave_1, icon_ir_wave_2;
// A computer has the IR (docs/ir-host.md).
extern const gfx_icon icon_ir_host;
extern const gfx_icon icon_phone, icon_usb, icon_computer;
// File types: app (.prc), database (.pdb), contact (.vcf), text or memo, other.
extern const gfx_icon icon_file_prc, icon_file_pdb, icon_file_vcf, icon_file_txt, icon_file_other;
extern const gfx_icon icon_lock, icon_clock;
// Battery, empty to full (16x8).
extern const gfx_icon *const icon_battery[5];
extern const gfx_icon icon_battery_0, icon_battery_1, icon_battery_2, icon_battery_3, icon_battery_4;
extern const gfx_icon icon_up, icon_down, icon_check, icon_cross, icon_right, icon_gear;
// A call out to the internet or to a BBS, and the inbox and outbox.
extern const gfx_icon icon_globe, icon_term, icon_inbox, icon_outbox;
extern const gfx_icon icon_stick, icon_folder;

#endif
