NAME = thread-test
SRCS = main.c sync.c cancel.c fork.c libc.c handoff.c
INC_PATH += $(NAVY_HOME)/libs/libos/src
LDFLAGS += --wrap=navy_wait_word --wrap=_syscall_ --wrap=calloc
include $(NAVY_HOME)/Makefile
