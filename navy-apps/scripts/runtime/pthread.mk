# All consumers of FILE and _reent must see the same Newlib layout.
CFLAGS += -ftls-model=local-exec -include $(NAVY_HOME)/libs/libos/include/navy/pthread_config.h

ifneq ($(NAVY_BUILD_GOALS),)
ifeq ($(NAVY_CXX_PROFILE),)
# As in cxx.mk, let GCC supply its own intrinsic headers before Newlib.
# The pinned stdatomic.h selects Clang builtins on newer GCC releases.
# Exclude the toolchain's default C library headers.
INC_PATH := $(shell $(CC) -print-file-name=include) $(INC_PATH)
CFLAGS += -nostdinc

# Keep C++ templates and inline utilities available to C-profile clients
# such as net-api. Navy's own C headers must precede all system paths.
ifneq ($(filter %.cc %.cpp,$(SRCS)),)
NAVY_CXX_HEADERS := $(shell $(CXX) -print-sysroot)/include/c++/$(shell $(CXX) -dumpfullversion)
NAVY_CXX_TARGET := $(shell $(CXX) -dumpmachine)
CXXFLAGS += -isystem $(NAVY_CXX_HEADERS) -isystem $(NAVY_CXX_HEADERS)/$(NAVY_CXX_TARGET)
endif
endif
endif

# Both Newlib versions pass the process-wide reent to fflush(NULL).
# Libos owns the stream walk so errors reach the caller's TLS instead.
# Intercept the matching implicit line flush in each Newlib's refill path.
ifneq ($(MAKECMDGOALS),archive)
LDFLAGS += --wrap=fflush --wrap=__sfp
ifeq ($(NAVY_RUNTIME),cxx-pthread)
# This Newlib takes the stream table lock even for per-thread stdio setup.
LDFLAGS += --wrap=_fwalk_sglue --wrap=__sinit
else
LDFLAGS += --wrap=_fwalk
endif
endif

ifneq ($(filter riscv32 riscv32e,$(ISA)),)
# The overlay must precede libc's own headers. Leave CFLAGS deferred so
# Newlib can still append its private POSIX headers in libc/compat.mk.
INC_PATH := $(NAVY_HOME)/scripts/runtime/time64 $(INC_PATH)
endif
