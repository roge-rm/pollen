# Screen preview on the PC: builds the device's drawing code with the
# scenarios in preview.c and writes PNGs. Run with: make -C firmware/s3/preview
CC ?= gcc
CFLAGS = -std=gnu99 -O1 -g -Wall -Wextra -Werror -I../main -I../../irda
OUT ?= /srv/downloads/temp/debug/pollen/ui-preview
BUILD = build
MAIN = ../main
SRCS = preview.c $(MAIN)/gfx.c $(MAIN)/gfx_font_small.c $(MAIN)/gfx_fonts.c $(MAIN)/gfx_icons.c \
       $(MAIN)/qr.c $(MAIN)/uidraw.c $(MAIN)/uimodel.c $(MAIN)/tzlist.c $(MAIN)/led_model.c $(MAIN)/saver.c $(MAIN)/usbfiles.c \
       $(MAIN)/pairlist.c
HDRS = $(MAIN)/gfx.h $(MAIN)/gfx_icons.h $(MAIN)/qr.h $(MAIN)/uidraw.h $(MAIN)/uimodel.h \
       $(MAIN)/uistate.h $(MAIN)/wifi.h $(MAIN)/phonebook.h $(MAIN)/tzlist.h $(MAIN)/saver.h $(MAIN)/usbfiles.h $(MAIN)/usbhost.h $(MAIN)/pairlist.h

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

# Web pages: builds main/web.c against web/stub, writes the pages to
# build/web/html and screenshots them with headless Chromium.
WEB_OUT ?= /srv/downloads/temp/debug/pollen/web-preview
WEB_SRCS = web/webpreview.c $(MAIN)/webcss.c $(MAIN)/webform.c $(MAIN)/fatname.c $(MAIN)/uimodel.c $(MAIN)/tzlist.c \
           $(MAIN)/usbfiles.c $(MAIN)/phonebook.c $(MAIN)/pairlist.c
WEB_CFLAGS = -std=gnu99 -O1 -g -Wall -Wextra -Werror -Iweb/stub -I../main -I../../irda

$(BUILD)/webpreview: $(WEB_SRCS) $(MAIN)/web.c $(wildcard $(MAIN)/*.h) $(wildcard web/stub/*.h web/stub/*/*.h)
	@mkdir -p $(BUILD)
	$(CC) $(WEB_CFLAGS) -o $@ $(WEB_SRCS)

web: $(BUILD)/webpreview
	rm -rf $(BUILD)/web && mkdir -p $(BUILD)/web
	./$(BUILD)/webpreview $(BUILD)/web
	cat $(BUILD)/web/sizes.txt
	python3 -I web/shots.py $(BUILD)/web/html $(WEB_OUT)

.PHONY: all run web fonts clean
