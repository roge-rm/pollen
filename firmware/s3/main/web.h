// SPDX-License-Identifier: GPL-3.0-or-later
// The web pages: status, Wi-Fi, time zone, phone book, files and the web
// password, served on port 80 to the PDA (dialled in, at 192.168.250.1) and
// to the Wi-Fi side (pollen.local over mDNS). Plain HTML with forms only.
//
// Requests from the PDA over PPP need no password. Requests over Wi-Fi need
// HTTP Basic auth as user "pollen" with the password in NVS (`pollen`
// namespace, key `webpass`); with none set they only get a page saying how
// to set one. Every POST that changes something also carries a token made
// at boot.
//
// Threading: the server runs its handlers one at a time in its own task.
// File pages hold the drive (storage.h) while they work and let it go after.
#ifndef WEB_H
#define WEB_H

#include <stdbool.h>

// From app_main after Wi-Fi, PPP and storage are up.
void web_start(void);

// Sets the web password, or turns it off with NULL or "". False if it
// doesn't pass web_pass_valid. Any task. The password is never logged.
bool web_pass_set(const char *pass);
bool web_pass_is_set(void);

// For a format: true if no page has the drive, and then none can take it
// until web_drive_unlock. Doesn't wait.
bool web_drive_lock(void);
void web_drive_unlock(void);

#endif
