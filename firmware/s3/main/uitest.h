// SPDX-License-Identifier: GPL-3.0-or-later
// Hardware test for the OLED, encoder and buttons: logs every input event and
// shows the states on the screen. P7's UI replaces it.
#ifndef UITEST_H
#define UITEST_H

// Starts the input handling and the test task (low priority).
void uitest_start(void);
// Prints the current input states, for the console.
void uitest_print(void);

#endif
