NAME = net-api
# Both Navy profiles can link the move-only C++23 client.
SRCS = main.c socket.cpp
ifeq ($(NET_THREAD_TEST),1)
SRCS += thread_socket.cpp thread_udp.c thread_tcp.c thread_dns.c
CFLAGS += -DNET_THREAD_TEST
endif
NET_TEST_PORT ?= 18080
CFLAGS += -DNET_TEST_PORT=$(NET_TEST_PORT)
include $(NAVY_HOME)/Makefile
