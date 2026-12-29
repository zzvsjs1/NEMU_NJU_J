# The pinned generated Newlib tree includes optional sources normally selected
# by configure. Supply its internal declarations and private headers explicitly;
# a bare-metal compiler must not borrow these headers from the host Linux SDK.
CFLAGS += -D_COMPILING_NEWLIB -D_NO_GETPASS
# Use libos's rename syscall so read-only mounts can reject either path.
# Newlib's fallback uses hard links, which Nanos-lite does not implement.
CFLAGS += -DHAVE_RENAME
INC_PATH += $(NAVY_HOME)/libs/libc/src/posix

# Navy has no terminal echo/signal-mask implementation for getpass (disabled
# above), scheduling/execvpe backend for posix_spawn, or separate stat64 ABI.
# These objects previously compiled with implicit declarations but could not be
# linked into a working application. Keep unsupported objects out of the archive.
SRCS := $(filter-out src/posix/posix_spawn.c src/reent/stat64r.c,$(SRCS))

# This pinned configuration does not enable _HAVE_LONG_DOUBLE. Only MIPS uses
# the supported _LDBL_EQ_DBL path; other targets would call the absent strtold_l.
# Do not enable the x87 conversion implementation for RISC-V binary128 values.
ifeq ($(filter -D_LDBL_EQ_DBL,$(CFLAGS)),)
SRCS := $(filter-out src/stdlib/wcstold.c,$(SRCS))
endif
