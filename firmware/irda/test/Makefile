# Host tests for the IrDA library. Run with: make -C firmware/irda/test
CC ?= gcc
CFLAGS = -std=gnu99 -O1 -g -Wall -Wextra -Werror -I.. -I../../s3/main
OUT = build
LIB = ../sir.c ../irlap.c ../irlmp.c ../ias.c ../tinytp.c ../obex.c ../obex_client.c ../beam.c
HDRS = ../sir.h ../irlap.h ../irlmp.h ../ias.h ../tinytp.h ../obex.h ../obex_client.h ../beam.h
SRCS = test_main.c test_sir.c test_capture.c test_link.c test_lmp.c test_obex.c test_obex_client.c test_beam.c test_fatname.c ../../s3/main/fatname.c test_owner.c ../../s3/main/owner.c $(LIB)

all: run

$(OUT)/irda_tests: $(SRCS) $(HDRS) ../../s3/main/fatname.h ../../s3/main/owner.h check.h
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
