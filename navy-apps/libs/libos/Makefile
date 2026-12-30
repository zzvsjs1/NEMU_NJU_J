ifeq ($(ISA), native)
COMPILE_COMMANDS_SCRIPT ?= $(if $(NAVY_HOME),$(abspath $(NAVY_HOME)/../scripts/update_compile_commands.py),$(abspath ../../../scripts/update_compile_commands.py))

build/native.so: src/native.cpp src/host_cursor.h include/sys/audio.h include/sys/framebuffer.h include/sys/ioctl_request.h Makefile
	mkdir -p build/
	g++ -std=c++23 -O2 -fPIC -shared -o build/native.so src/native.cpp -ldl -lSDL2
	@if [ "$(COMPILE_COMMANDS)" = "1" ]; then \
		python3 "$(COMPILE_COMMANDS_SCRIPT)" add \
			--directory "$(abspath .)" \
			--file "$(abspath src/native.cpp)" \
			--output "$(abspath build/native.so)" \
			-- g++ -std=c++23 -O2 -fPIC -shared -o "$(abspath build/native.so)" "$(abspath src/native.cpp)" -ldl -lSDL2; \
	fi

else
NAME = libos
SRCS = src/syscall.c src/nanos_abi.c src/posix.c src/inet.c src/wait.c src/crt0/crt0.c src/crt0/start.S
SRCS += src/pthread/lock.c src/pthread/thread.c src/pthread/attributes.c \
        src/pthread/sync.c src/pthread/newlib.c src/pthread/reentrant.c
# Games using the C profile need just allocation operators and a DSO handle.
# The C++ profile gets these from libstdc++ and GCC's crtbegin.o.
ifeq ($(filter cxx cxx-pthread,$(NAVY_RUNTIME)),)
SRCS += src/cpp.cpp
endif
include $(NAVY_HOME)/Makefile
endif
