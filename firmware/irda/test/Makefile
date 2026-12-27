# Host tests for the IrDA library. Run with: make -C firmware/irda/test
CC ?= gcc
CFLAGS = -std=gnu99 -O1 -g -Wall -Wextra -Werror -I.. -I../../s3/main -I../../s3/components/pngle
OUT = build
LIB = ../sir.c ../irlap.c ../irlmp.c ../ias.c ../tinytp.c ../obex.c ../obex_client.c ../beam.c ../ircomm.c ../modem.c ../dialup.c
GFX = ../../s3/main/gfx.c ../../s3/main/gfx_font_small.c ../../s3/main/gfx_fonts.c ../../s3/main/gfx_icons.c ../../s3/main/qr.c
HDRS = ../sir.h ../irlap.h ../irlmp.h ../ias.h ../tinytp.h ../obex.h ../obex_client.h ../beam.h ../ircomm.h ../modem.h ../dialup.h
SRCS = test_main.c test_sir.c test_capture.c test_link.c test_lmp.c test_obex.c test_obex_client.c test_beam.c test_modem.c test_dialup.c test_fatname.c ../../s3/main/fatname.c test_owner.c ../../s3/main/owner.c test_bytering.c ../../s3/main/bytering.c test_cmdargs.c ../../s3/main/cmdargs.c test_uimodel.c ../../s3/main/uimodel.c test_phonebook.c ../../s3/main/phonebook.c test_telnet.c ../../s3/main/telnet.c test_webform.c ../../s3/main/webform.c test_gfx.c test_qr.c test_tzlist.c ../../s3/main/tzlist.c test_led.c ../../s3/main/led_model.c test_saver.c ../../s3/main/saver.c test_usbfiles.c ../../s3/main/usbfiles.c test_tlsreq.c ../../s3/main/tlsreq.c test_pairlist.c ../../s3/main/pairlist.c test_irhost.c test_sync.c ../../s3/main/irhost.c test_irkey.c ../../s3/main/irkey.c test_rawlink.c ../../s3/main/rawlink.c test_charset.c ../../s3/main/charset.c test_urlx.c ../../s3/main/urlx.c test_httpx.c ../../s3/main/httpx.c test_htmlfilter.c ../../s3/main/htmlfilter.c test_pagesplit.c ../../s3/main/pagesplit.c test_jsonx.c ../../s3/main/jsonx.c test_wikipage.c ../../s3/main/wikipage.c test_wikitext.c ../../s3/main/wikitext.c ../../s3/main/wikiart.c test_wikidoc.c ../../s3/main/wikidoc.c ../../s3/main/palmdoc.c test_gunzip.c ../../s3/main/gunzip.c test_picture.c ../../s3/main/picscale.c ../../s3/main/picdither.c ../../s3/main/gifenc.c ../../s3/main/gifdec.c $(GFX) $(LIB)

all: run

# miniz (tinfl, for gunzip.c), built as it is without our warnings.
MINIZ = $(OUT)/miniz.o
$(MINIZ): ../../s3/components/pngle/miniz.c
	@mkdir -p $(OUT)
	$(CC) -O1 -g -w -c -o $@ $<

$(OUT)/irda_tests: $(SRCS) $(HDRS) $(MINIZ) ../../s3/main/fatname.h ../../s3/main/owner.h ../../s3/main/bytering.h ../../s3/main/cmdargs.h ../../s3/main/uimodel.h ../../s3/main/wifi.h ../../s3/main/phonebook.h ../../s3/main/telnet.h ../../s3/main/webform.h ../../s3/main/gfx.h ../../s3/main/gfx_icons.h ../../s3/main/qr.h ../../s3/main/tzlist.h ../../s3/main/led_model.h ../../s3/main/saver.h ../../s3/main/usbfiles.h ../../s3/main/tlsreq.h ../../s3/main/pairlist.h ../../s3/main/charset.h ../../s3/main/urlx.h ../../s3/main/httpx.h ../../s3/main/htmlfilter.h ../../s3/main/pagesplit.h ../../s3/main/jsonx.h ../../s3/main/wikipage.h ../../s3/main/wikitext.h ../../s3/main/wikiart.h ../../s3/main/wikidoc.h ../../s3/main/palmdoc.h ../../s3/main/gunzip.h ../../s3/main/picscale.h ../../s3/main/picdither.h ../../s3/main/gifenc.h ../../s3/main/gifdec.h ../../s3/main/irhost.h ../../s3/main/irkey.h ../../s3/main/rawlink.h check.h
	@mkdir -p $(OUT)
	$(CC) $(CFLAGS) -o $@ $(SRCS) $(MINIZ)

# The library itself must stay plain C99.
c99: $(LIB) $(HDRS)
	$(CC) -std=c99 -pedantic -Wall -Wextra -Werror -fsyntax-only $(LIB)

run: c99 $(OUT)/irda_tests
	./$(OUT)/irda_tests

# The secure IR link's TLS 1.3 server (tlspsk.c) against an mbedTLS client,
# both built from ESP-IDF's mbedTLS. Run with: make -C firmware/irda/test tls
IDF_PATH ?= /mnt/scratch/pollen/esp-idf
MBEDTLS = $(IDF_PATH)/components/mbedtls/mbedtls
MBEDTLS_SRCS = $(wildcard $(MBEDTLS)/library/*.c)
MBEDTLS_OBJS = $(patsubst $(MBEDTLS)/library/%.c,$(OUT)/mbedtls/%.o,$(MBEDTLS_SRCS))
TLS_CFLAGS = -std=gnu99 -O1 -g -I. -I../../s3/main -I$(MBEDTLS)/include -I$(MBEDTLS)/library \
             -DMBEDTLS_USER_CONFIG_FILE='"tls13_config.h"'

$(OUT)/mbedtls/%.o: $(MBEDTLS)/library/%.c tls13_config.h ../../s3/main/mbedtls_user.h
	@mkdir -p $(OUT)/mbedtls
	@$(CC) $(TLS_CFLAGS) -w -c -o $@ $<

$(OUT)/tls_tests: test_tlspsk.c ../../s3/main/tlspsk.c ../../s3/main/tlspsk.h ../../s3/main/pairlist.c $(MBEDTLS_OBJS)
	$(CC) $(TLS_CFLAGS) -Wall -Wextra -Werror -o $@ test_tlspsk.c ../../s3/main/tlspsk.c ../../s3/main/pairlist.c \
	    $(MBEDTLS_OBJS)

tls: $(OUT)/tls_tests
	./$(OUT)/tls_tests

clean:
	rm -rf $(OUT)

.PHONY: all run clean c99 tls
