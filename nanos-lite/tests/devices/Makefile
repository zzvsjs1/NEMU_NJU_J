CC ?= cc
CFLAGS ?= -std=gnu17 -Wall -Wextra -Werror -O2 -g
AM = ../../../abstract-machine
LIBOS = ../../../navy-apps/libs/libos
CPPFLAGS += -I../stubs -I../../include -I../../src -I$(LIBOS)/src -I$(LIBOS)/include \
	-I$(AM)/am/include -idirafter $(AM)/klib/include -I$(AM)/am/src/platform/nemu/include

.PHONY: test clean

test: test_devices test_vga
	./test_devices input
	./test_devices framebuffer
	./test_devices ioctl
	./test_devices audio
	./test_vga

# The NEMU capture register holds a 32-bit guest pointer. Keep the static
# simulated device memory below 4 GiB in the host process as well.
test_devices: test_devices.c ../../src/device.c ../../include/device.h \
	$(AM)/am/src/platform/nemu/ioe/audio.c $(AM)/am/include/amdev.h $(AM)/am/src/platform/nemu/include/nemu.h
	$(CC) $(CPPFLAGS) $(CFLAGS) -fno-pie -no-pie -o $@ $<

test_vga: test_vga.c ../../../nemu/src/device/vga.c ../../../nemu/src/device/guest-read.h $(AM)/am/src/platform/nemu/include/nemu.h
	$(CC) $(CFLAGS) -I../stubs -I../../../nemu/include -o $@ $<

clean:
	rm -f test_devices test_vga
