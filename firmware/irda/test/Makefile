# Host tests for the IrDA library. Run with: make -C firmware/irda/test
CC ?= gcc
CFLAGS = -std=gnu99 -O1 -g -Wall -Wextra -Werror -I.. -I../../s3/main
OUT = build
LIB = ../sir.c ../irlap.c ../irlmp.c ../ias.c ../tinytp.c ../obex.c ../obex_client.c ../beam.c ../ircomm.c ../modem.c ../dialup.c
HDRS = ../sir.h ../irlap.h ../irlmp.h ../ias.h ../tinytp.h ../obex.h ../obex_client.h ../beam.h ../ircomm.h ../modem.h ../dialup.h
SRCS = test_main.c test_sir.c test_capture.c test_link.c test_lmp.c test_obex.c test_obex_client.c test_beam.c test_modem.c test_dialup.c test_fatname.c ../../s3/main/fatname.c test_owner.c ../../s3/main/owner.c test_bytering.c ../../s3/main/bytering.c test_cmdargs.c ../../s3/main/cmdargs.c test_uimodel.c ../../s3/main/uimodel.c test_phonebook.c ../../s3/main/phonebook.c test_telnet.c ../../s3/main/telnet.c test_webform.c ../../s3/main/webform.c $(LIB)

all: run

$(OUT)/irda_tests: $(SRCS) $(HDRS) ../../s3/main/fatname.h ../../s3/main/owner.h ../../s3/main/bytering.h ../../s3/main/cmdargs.h ../../s3/main/uimodel.h ../../s3/main/wifi.h ../../s3/main/phonebook.h ../../s3/main/telnet.h ../../s3/main/webform.h check.h
	@mkdir -p $(OUT)
	$(CC) $(CFLAGS) -o $@ $(SRCS)

# The library itself must stay plain C99.
c99: $(LIB) $(HDRS)
	$(CC) -std=c99 -pedantic -Wall -Wextra -Werror -fsyntax-only $(LIB)

run: c99 $(OUT)/irda_tests
	./$(OUT)/irda_tests

clean:
	rm -rf $(OUT)

.PHONY: all run clean c99
