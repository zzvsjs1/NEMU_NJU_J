NAME = toolchain-test
SRCS = main.cpp gnu17.c

# Probe the default guest C runtime with the same libraries as applications.
ifeq ($(filter native cxx cxx-pthread,$(ISA) $(NAVY_RUNTIME)),)
SRCS += passwd.c libc-soft-math-test.c
vpath libc-soft-math-test.c $(NAVY_HOME)/tests
CFLAGS += -DTEST_NAVY_NEWLIB
LDFLAGS += --wrap=fopen
endif

include $(NAVY_HOME)/Makefile
