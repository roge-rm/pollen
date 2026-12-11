// SPDX-License-Identifier: GPL-3.0-or-later
// FatFs with exFAT on, for flash drives. Force-included (see the project's
// CMakeLists.txt) ahead of every file that can see ff.h: it reads ESP-IDF's
// ffconf.h first, whose include guard then keeps the later includes of it
// from setting FF_FS_EXFAT back to 0.
#ifndef FFCONF_EXFAT_H
#define FFCONF_EXFAT_H

#include "ffconf.h"
#undef FF_FS_EXFAT
#define FF_FS_EXFAT 1

#endif
