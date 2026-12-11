// SPDX-License-Identifier: GPL-3.0-or-later
// SSD1306 128x64 OLED on I2C. Draws into a 1 KB framebuffer that display_flush
// sends in one transfer. Text is a 6x8 cell font, 21 columns by 8 rows.
// Call from one task only; the bus is used by nothing else.
#ifndef DISPLAY_H
#define DISPLAY_H

#include <stdbool.h>
#include <stdint.h>

#define DISPLAY_COLS 21
#define DISPLAY_ROWS 8

// Probes 0x3C then 0x3D. False (and nothing else works) if neither answers.
bool display_init(void);
// I2C address that answered, 0 if none.
uint8_t display_address(void);
void display_clear(void);
// Writes text with its first character at column col, row row (cells).
// Characters off the right edge are cut; non-ASCII shows as '?'.
void display_text(int col, int row, const char *s);
// Swaps the pixels of a whole row, to highlight it.
void display_invert_row(int row);
// Panel on or off (the framebuffer is kept). Off saves power.
void display_power(bool on);
// SSD1306 contrast, 0 to 255.
void display_contrast(uint8_t level);
// Sends the framebuffer to the panel. Blocks for about 25 ms.
void display_flush(void);

#endif
