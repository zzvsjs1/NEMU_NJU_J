NAME = toolchain-test
SRCS = main.cpp gnu17.c

# Only the guest C runtime uses Navy's pinned Newlib and compiler-rt.
ifeq ($(filter native cxx cxx-pthread,$(ISA) $(NAVY_RUNTIME)),)
SRCS += passwd.c
CFLAGS += -DTEST_NAVY_NEWLIB
LDFLAGS += --wrap=fopen
endif

include $(NAVY_HOME)/Makefile
