NAME = klib
SRCS = $(shell find src/ -name "*.c")
ifeq ($(AM_CXX_RUNTIME),1)
SRCS += src/new.cc
endif
include $(AM_HOME)/Makefile
