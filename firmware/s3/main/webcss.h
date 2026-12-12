// SPDX-License-Identifier: GPL-3.0-or-later
// The web pages' stylesheet. Browsers keep it for a year, so the number in
// its URL goes up whenever webcss.c changes.
#ifndef WEBCSS_H
#define WEBCSS_H

#include <stddef.h>

#define WEB_CSS_URL "/s2.css"

extern const char web_css[];
extern const size_t web_css_len;

#endif
