# The pinned generated Newlib tree includes optional sources normally selected
# by configure. Supply its internal declarations and private headers explicitly;
# a bare-metal compiler must not borrow these headers from the host Linux SDK.
CFLAGS += -D_COMPILING_NEWLIB -D_NO_GETPASS
# Use libos's rename syscall so read-only mounts can reject either path.
# Newlib's fallback uses hard links, which Nanos-lite does not implement.
CFLAGS += -DHAVE_RENAME
INC_PATH += $(NAVY_HOME)/libs/libc/src/posix

# Newlib's getpwent scans int values into 16-bit uid_t and gid_t fields.
# Keep the lookup functions used by glob without editing the pinned tree.
SRCS := $(filter-out src/unix/getpwent.c,$(SRCS)) passwd.c
vpath passwd.c $(NAVY_HOME)/scripts/libc

# The upstream wrappers explicitly undefine errno and use a process-wide int.
# libos supplies _r entry points, __getreent and Newlib's retargetable locks.
CFLAGS += -DREENTRANT_SYSCALLS_PROVIDED
# Match the threaded C++ sysroot. Without this option Newlib treats %ll
# as %l, consuming the wrong argument width on the 32-bit targets.
CFLAGS += -D_WANT_IO_LONG_LONG=1
SRCS := $(filter-out src/reent/getreent.c src/misc/lock.c,$(SRCS))

# Keep the pinned sources intact. Apply these two corrections to private
# build copies, checking the expected expressions when the pin changes.
# As in mktime.c, widen before multiplying days by seconds on ILP32.
NAVY_TZ_SOURCES := tzcalc_limits.c tzset_r.c
SRCS := $(filter-out $(addprefix src/time/,$(NAVY_TZ_SOURCES)),$(SRCS)) $(NAVY_TZ_SOURCES)
vpath tz%.c $(DST_DIR)
$(addprefix $(DST_DIR)/,$(NAVY_TZ_SOURCES:.c=.o)): private CFLAGS += -iquote $(WORK_DIR)/src/time

$(DST_DIR)/tzcalc_limits.c: src/time/tzcalc_limits.c $(NAVY_HOME)/scripts/libc/compat.mk
	@grep -Fq 'change = days * SECSPERDAY' $<
	@sed 's/change = days \* SECSPERDAY/change = (time_t) days * SECSPERDAY/' $< > $@.tmp
	@mv $@.tmp $@

# Without TZ, localtime_r and mktime must both return to GMT. The pinned
# tzset resets the public name and offset but leaves both rules stale.
$(DST_DIR)/tzset_r.c: src/time/tzset_r.c $(NAVY_HOME)/scripts/libc/compat.mk
	@grep -Fq '_timezone = 0;' $<
	@sed 's/_timezone = 0;/_timezone = tz->__tzrule[0].offset = tz->__tzrule[1].offset = 0;/' $< > $@.tmp
	@mv $@.tmp $@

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
