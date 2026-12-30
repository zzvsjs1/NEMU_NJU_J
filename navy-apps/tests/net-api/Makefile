NAME = net-api
# Both Navy profiles can link the move-only C++23 client.
SRCS = main.c socket.cpp
ifeq ($(NET_LAN_STANDBY),1)
SRCS = lan.c
endif
ifeq ($(NET_THREAD_TEST),1)
SRCS += thread_socket.cpp thread_udp.c thread_tcp.c thread_dns.c
CFLAGS += -DNET_THREAD_TEST
endif
ifeq ($(NET_SERVER_TEST),1)
SRCS += thread_server.cpp
CFLAGS += -DNET_SERVER_TEST
endif
NET_TEST_PORT ?= 18080
NET_TEST_HOST ?= 10.0.2.2
CFLAGS += -DNET_TEST_PORT=$(NET_TEST_PORT) -DNET_TEST_HOST=\"$(NET_TEST_HOST)\"
include $(NAVY_HOME)/Makefile
