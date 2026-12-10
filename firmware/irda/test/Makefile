# Host tests for the IrDA library. Run with: make -C firmware/irda/test
CC ?= gcc
CFLAGS = -std=gnu99 -O1 -g -Wall -Wextra -Werror -I..
OUT = build
SRCS = test_main.c test_sir.c test_capture.c test_link.c ../sir.c ../irlap.c

all: run

$(OUT)/irda_tests: $(SRCS) ../sir.h ../irlap.h check.h
	@mkdir -p $(OUT)
	$(CC) $(CFLAGS) -o $@ $(SRCS)

# The library itself must stay plain C99.
c99: ../sir.c ../irlap.c ../sir.h ../irlap.h
	$(CC) -std=c99 -pedantic -Wall -Wextra -Werror -fsyntax-only ../sir.c ../irlap.c

run: c99 $(OUT)/irda_tests
	./$(OUT)/irda_tests

clean:
	rm -rf $(OUT)

.PHONY: all run clean c99
