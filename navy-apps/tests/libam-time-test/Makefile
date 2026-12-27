NAME = libam-time-test
SRCS = main.c
LIBS += libam libndl
include $(NAVY_HOME)/Makefile

# libam sets up the AM header links on the first build.
$(DST_DIR)/main.o: | $(NAVY_HOME)/libs/libam/build/libam-$(BUILD_ISA).a
