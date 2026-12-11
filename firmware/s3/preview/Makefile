# Screen preview on the PC: builds the device's drawing code with the
# scenarios in preview.c and writes PNGs. Run with: make -C firmware/s3/preview
CC ?= gcc
CFLAGS = -std=gnu99 -O1 -g -Wall -Wextra -Werror -I../main -I../../irda
OUT ?= /srv/downloads/temp/debug/pollen/ui-preview
BUILD = build
MAIN = ../main
SRCS = preview.c $(MAIN)/gfx.c $(MAIN)/gfx_font_small.c $(MAIN)/gfx_fonts.c $(MAIN)/gfx_icons.c \
       $(MAIN)/qr.c $(MAIN)/uidraw.c $(MAIN)/uimodel.c $(MAIN)/tzlist.c $(MAIN)/led_model.c $(MAIN)/saver.c $(MAIN)/usbfiles.c
HDRS = $(MAIN)/gfx.h $(MAIN)/gfx_icons.h $(MAIN)/qr.h $(MAIN)/uidraw.h $(MAIN)/uimodel.h \
       $(MAIN)/uistate.h $(MAIN)/wifi.h $(MAIN)/phonebook.h $(MAIN)/tzlist.h $(MAIN)/saver.h $(MAIN)/usbfiles.h $(MAIN)/usbhost.h

all: run

$(BUILD)/preview: $(SRCS) $(HDRS)
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS) -o $@ $(SRCS) -lpng

run: $(BUILD)/preview
	./$(BUILD)/preview $(OUT)

# Remakes main/gfx_fonts.c and main/gfx_icons.c (needs Pillow and xfonts-base).
fonts:
	python3 -I mkgfx.py

clean:
	rm -rf $(BUILD)

.PHONY: all run fonts clean
