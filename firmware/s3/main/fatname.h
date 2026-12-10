// SPDX-License-Identifier: GPL-3.0-or-later
// File names and paths for the FAT storage. Plain C, so the host tests in
// firmware/irda/test cover it too.
#ifndef FATNAME_H
#define FATNAME_H

#include <stdbool.h>
#include <stddef.h>

// Copies name (UTF-8) to out as a FAT-safe name: control and reserved
// characters become '_', as does the first letter of a DOS device name (CON,
// PRN, AUX, NUL, COM1-9, LPT1-9, with or without an extension); leading and
// trailing dots and spaces go. Names over max_units UTF-16 units are cut at
// a character, keeping an extension of up to 10 bytes, and *cut is set.
// out may come back empty.
void fat_safe_name(const char *name, char *out, size_t outsz, size_t max_units, bool *cut);

// True if path has no ".." part, so it stays under the folder it's joined to.
bool fat_path_ok(const char *path);

#endif
