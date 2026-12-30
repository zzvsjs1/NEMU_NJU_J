CC ?= cc
CFLAGS ?= -std=c11 -O2 -g -Wall -Wextra -Werror
CPPFLAGS += -I../../include -I../../src -I../../../navy-apps/libs/libos/src
OUT ?= build

.PHONY: test clean

test: $(OUT)/test_scheduler
	$(CC) $(CPPFLAGS) $(CFLAGS) -fsyntax-only test_thread_abi.c
	$(OUT)/test_scheduler

$(OUT)/test_scheduler: test_scheduler.c ../../src/scheduler.c ../../include/scheduler.h ../../src/process_time.h
	@mkdir -p $(OUT)
	$(CC) $(CPPFLAGS) $(CFLAGS) test_scheduler.c ../../src/scheduler.c -o $@

clean:
	rm -f $(OUT)/test_scheduler
