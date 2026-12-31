CC ?= cc
CFLAGS ?= -std=c11 -Wall -Wextra -Werror -g
CPPFLAGS += -I../stubs -I../../include -I../../src -I../../../navy-apps/libs/libos/src

.PHONY: test clean

test: test_fs_ipc
	./test_fs_ipc

test_fs_ipc: test_fs_ipc.c ../../src/fs.c ../../src/fs_ipc.c ../../src/fs_internal.h ../../include/fs.h ../../src/fs_path.c
	$(CC) $(CPPFLAGS) $(CFLAGS) -o $@ test_fs_ipc.c ../../src/fs_path.c

clean:
	rm -f test_fs_ipc
