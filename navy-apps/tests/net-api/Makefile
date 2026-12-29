NAME = net-api
# The move-only C++23 client needs only inline library facilities, so the
# legacy runtime can link it on architectures without a full C++ runtime.
SRCS = main.c socket.cpp
NET_TEST_PORT ?= 18080
CFLAGS += -DNET_TEST_PORT=$(NET_TEST_PORT)
include $(NAVY_HOME)/Makefile
