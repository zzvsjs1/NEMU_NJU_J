CC ?= cc
CFLAGS ?= -std=c11 -Wall -Wextra -Werror -g
CPPFLAGS += -I../stubs -I../../include -I../../src

.PHONY: test clean

test: test_mm
	./test_mm

test_mm: test_mm.c ../../src/mm.c ../../src/pagewalk.h
	$(CC) $(CPPFLAGS) $(CFLAGS) -o $@ test_mm.c

clean:
	rm -f test_mm
