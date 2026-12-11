// SPDX-License-Identifier: GPL-3.0-or-later
// phonebook.txt on the drive, kept parsed in RAM. The copy is read again
// each time Pollen mounts the volume (boot, format, each take-back from the
// computer) and after the console's changes, so a dial or the screen never
// takes the drive. Any task but the irda task (phonefile_try_route aside):
// the copy is behind a mutex.
#ifndef PHONEFILE_H
#define PHONEFILE_H

#include <stdbool.h>
#include <stdint.h>
#include "phonebook.h"
#include "storage.h"

#define PHONEBOOK_PATH STORAGE_BASE "/phonebook.txt"

typedef enum {
    PHONEFILE_OK,
    PHONEFILE_NO_DRIVE,     // the computer didn't let go of the drive in time
    PHONEFILE_NO_STORAGE,   // not mounted
    PHONEFILE_NO_MEMORY,
    PHONEFILE_TOO_BIG,      // the file would pass PHONEBOOK_FILE_MAX
    PHONEFILE_FULL,         // PHONEBOOK_MAX entries already
    PHONEFILE_WRITE,        // couldn't write it
} phonefile_result;

// From storage_init, before the first mount.
void phonefile_init(void);
// Reads the file into the copy. Call with the volume mounted and held (the
// storage task after a mount). A missing file is an empty phone book.
void phonefile_reload(void);
// The copy as of the last reload; empty if there's none.
void phonefile_cached(phonebook *pb);
// Where a dial string goes, from the copy, without waiting: false if the
// copy is being changed right now. For the irda task.
bool phonefile_try_route(const char *dialled, phonebook_entry *out, phonebook_route *route);
// Writes the commented example if there's no phonebook.txt. Call holding
// the drive, with it mounted.
void phonefile_example(void);
// Rewrites the file as phonebook_rewrite does, writing the example first
// if it's missing, and updates the copy. *removed gets how many lines del
// took out.
phonefile_result phonefile_change(const char *del, const char *add, int strict, int *removed);
const char *phonefile_error(phonefile_result r);

#endif
