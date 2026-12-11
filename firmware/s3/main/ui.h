// SPDX-License-Identifier: GPL-3.0-or-later
// The screen, encoder and buttons: status, outbox (beam a file), inbox and
// settings.
//
// Threading: the UI task (low priority, core 0, away from the irda task) is
// the only one that draws or calls display_*. It reads IrDA state from
// uistate.h and other state from the modules' own getters, and acts through
// control.h, never calling into the IrDA stack.
#ifndef UI_H
#define UI_H

// Starts the input handling and the UI task. After storage, Wi-Fi and the
// irda task's queues are up.
void ui_start(void);
// Prints the encoder and button states, for the console.
void ui_print_input(void);

#endif
