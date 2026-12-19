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

# Web proxy filter: builds proxytool, which runs a saved page through the
# filter and page split, or turns a picture into the GIF the PDA gets.
# Run it as
#   build/proxytool PAGE.html URL $(PROXY_OUT)/NAME [go|proxy] [charset] [page KB] [pictures width]
#   build/proxytool pic PICTURE OUT.gif [grey|colour] [width]
#   build/proxytool wikifeed LANG [OUTDIR] [REPLY.json] [go|proxy]
#   build/proxytool wiki LANG TITLE [SECTION|all|langs|fullN] [OUTDIR] [REPLY.json] [go|proxy] [pics]
#   build/proxytool wikidoc LANG TITLE [OUTDIR] [REPLY.json]
# wikifeed fetches today's Wikipedia feed with curl (or reads REPLY.json)
# and writes the page Pollen makes from it to $(PROXY_OUT); wiki does the
# same for an article's first page (SECTION 0), a section, all of them,
# its languages list or section N's Full version; wikidoc writes the
# whole article as Save makes it, a .pdb and a .txt. All ask for gzip.
# JPEGs need esp_jpeg in ../managed_components (idf.py fetches it).
PROXY_OUT ?= /srv/downloads/temp/debug/pollen/proxy
PROXY_SRCS = proxy.c $(MAIN)/htmlfilter.c $(MAIN)/charset.c $(MAIN)/urlx.c $(MAIN)/pagesplit.c \
             $(MAIN)/jsonx.c $(MAIN)/wikipage.c $(MAIN)/wikitext.c $(MAIN)/wikiart.c $(MAIN)/wikidoc.c $(MAIN)/palmdoc.c $(MAIN)/httpx.c \
             $(MAIN)/gunzip.c $(MAIN)/picture.c $(MAIN)/picscale.c $(MAIN)/picdither.c $(MAIN)/gifenc.c $(MAIN)/gifdec.c
PROXY_HDRS = $(MAIN)/htmlfilter.h $(MAIN)/charset.h $(MAIN)/urlx.h $(MAIN)/pagesplit.h \
             $(MAIN)/jsonx.h $(MAIN)/wikipage.h $(MAIN)/wikitext.h $(MAIN)/wikiart.h $(MAIN)/wikidoc.h $(MAIN)/palmdoc.h $(MAIN)/httpx.h \
             $(MAIN)/gunzip.h $(MAIN)/picture.h $(MAIN)/picscale.h $(MAIN)/picdither.h $(MAIN)/gifenc.h $(MAIN)/gifdec.h
PNGLE = ../components/pngle
TJPGD = ../managed_components/espressif__esp_jpeg/tjpgd
PIC_INC = -Ipic -I$(PNGLE) -I$(TJPGD)
# The decoders from elsewhere, built as they are without our warnings.
PIC_LIBS = $(BUILD)/pngle.o $(BUILD)/miniz.o $(BUILD)/tjpgd.o

$(BUILD)/pngle.o: $(PNGLE)/pngle.c $(PNGLE)/pngle.h
	@mkdir -p $(BUILD)
	$(CC) -O1 -g -w -DPNGLE_NO_GAMMA_CORRECTION -c -o $@ $<
$(BUILD)/miniz.o: $(PNGLE)/miniz.c
	@mkdir -p $(BUILD)
	$(CC) -O1 -g -w -c -o $@ $<
$(BUILD)/tjpgd.o: $(TJPGD)/tjpgd.c pic/sdkconfig.h
	@mkdir -p $(BUILD)
	$(CC) -O1 -g -w -Ipic -c -o $@ $<

$(BUILD)/proxytool: $(PROXY_SRCS) $(PROXY_HDRS) $(PIC_LIBS)
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS) $(PIC_INC) -o $@ $(PROXY_SRCS) $(PIC_LIBS)

proxy: $(BUILD)/proxytool

.PHONY: all run web fonts clean proxy
