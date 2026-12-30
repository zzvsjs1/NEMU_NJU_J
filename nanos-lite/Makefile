HAS_NAVY = 1
RAMDISK_FILE = build/ramdisk.img
NANOS_INIT ?= games
NANOS_SCHED ?= fair
NANOS_SCHED_STATS ?= 0

# A shorter quantum helps interactive applications share a CPU. Only Nanos
# launches override the emulator's general-purpose guest timer default.
export NEMU_SCHED_HZ ?= 250

# Nanos user programmes use word atomics. A bare RV32E AM build still uses
# its own preset, which deliberately omits A.
ifeq ($(ARCH),riscv32e-nemu)
export RV32E_A := 1
ifneq ($(RV32E_A),1)
$(error Nanos requires RV32E_A=1 for its user runtime)
endif
endif

ifeq ($(NANOS_SCHED),foreground)
CFLAGS += -DNANOS_PREFER_FOREGROUND
else ifneq ($(NANOS_SCHED),fair)
$(error NANOS_SCHED must be fair or foreground)
endif

ifeq ($(NANOS_SCHED_STATS),1)
CFLAGS += -DNANOS_SCHED_STATS
else ifneq ($(NANOS_SCHED_STATS),0)
$(error NANOS_SCHED_STATS must be 0 or 1)
endif

# NWM and its regression workloads share the same process/IPC implementation.
# Keep image selection explicit so the default games image remains available.
ifneq ($(filter nwm nwm-smoke,$(NANOS_INIT)),)
CFLAGS += -DNANOS_NWM_MODE
NAVY_APPS := nwm nterm fceux NavyMusicPlayer
NAVY_TESTS :=
ifeq ($(NANOS_INIT),nwm-smoke)
CFLAGS += -DNANOS_NWM_SMOKE
NAVY_APPS := nwm
NAVY_TESTS := nwm-client-test
endif
NAVY_UPDATE_APP_ARGS += APPS="$(NAVY_APPS)" TESTS="$(NAVY_TESTS)"
else ifneq ($(NANOS_INIT),games)
CFLAGS += -DNANOS_SINGLE_APP=\"$(NANOS_INIT)\"
# A single boot target can be an application or a test. Explicit image lists
# still take precedence, e.g. when a test launches additional applications.
NAVY_APPS ?= $(if $(wildcard $(NAVY_HOME)/apps/$(NANOS_INIT)/Makefile),$(NANOS_INIT))
NAVY_TESTS ?= $(filter-out $(NAVY_APPS),$(NANOS_INIT))
NAVY_UPDATE_APP_ARGS += APPS="$(NAVY_APPS)" TESTS="$(NAVY_TESTS)"
endif

ifneq ($(filter nwm nwm-smoke nwm-launcher-test,$(NANOS_INIT)),)
CFLAGS += -DNANOS_WINDOW_MANAGER
endif

ifeq ($(STRACE),1)
CFLAGS += -DSTRACE
endif

# Every paged MIPS framebuffer needs the direct-mapped DMA bounce buffer.
ifeq ($(ARCH),mips32-nemu)
CFLAGS += -DNANOS_INIT_MIPS32_PA4
ifeq ($(NANOS_INIT),games)
NAVY_TESTS := hello
NAVY_UPDATE_APP_ARGS += VME=1 EXTRA_APPS="menu nterm nslider NavyMusicPlayer" TESTS="$(NAVY_TESTS)"
endif
endif

NAME = nanos-lite
SRCS = $(shell find -L ./src/ -name "*.c" -o -name "*.cpp" -o -name "*.S")
SRCS := $(filter-out ./src/fs/%.c ./src/net/%.c,$(SRCS))

# Keep normal builds offline and free of networking dependencies.
NANOS_NET ?= 0
ifeq ($(NANOS_NET),1)
CFLAGS += -DNANOS_NET
LWIP_SRC := vendor/lwip/src
LWIP_SRCS := $(addprefix $(LWIP_SRC)/core/,init.c def.c dns.c inet_chksum.c ip.c mem.c memp.c netif.c pbuf.c \
              stats.c sys.c tcp.c tcp_in.c tcp_out.c timeouts.c udp.c \
              ipv4/acd.c ipv4/dhcp.c ipv4/etharp.c ipv4/icmp.c ipv4/ip4.c ipv4/ip4_addr.c)
LWIP_SRCS += $(LWIP_SRC)/netif/ethernet.c
INC_PATH += src/net $(LWIP_SRC)/include
SRCS += src/net/net.c src/net/socket.c $(LWIP_SRCS)
ifeq ($(NANOS_NET_TEST),1)
SRCS += tests/net-stack/main.c
CFLAGS += -DNANOS_NET_TEST -DNET_TEST_PORT=$(NET_TEST_PORT)
endif
ifneq ($(strip $(NET_TEST_DNS_PORT)),)
CFLAGS += -DNET_TEST_DNS_PORT=$(NET_TEST_DNS_PORT)
endif
else ifeq ($(NANOS_NET_TEST),1)
$(error NANOS_NET_TEST=1 requires NANOS_NET=1)
endif

FS_MODE ?= fat32
SUPPORTED_FS_MODES = flat fat32
FS_MODE_HELPER_GOALS = clean clean-all html init
FS_MODE_CHECK_GOALS := $(if $(MAKECMDGOALS),$(filter-out $(FS_MODE_HELPER_GOALS),$(MAKECMDGOALS)),__default__)

ifneq ($(FS_MODE_CHECK_GOALS),)
ifneq ($(words $(FS_MODE)),1)
$(error unsupported FS_MODE=$(FS_MODE), expected exactly one of: $(SUPPORTED_FS_MODES))
endif
ifeq ($(filter $(SUPPORTED_FS_MODES),$(FS_MODE)),)
$(error unsupported FS_MODE=$(FS_MODE), expected exactly one of: $(SUPPORTED_FS_MODES))
endif
ifeq ($(FS_MODE),flat)
SRCS += src/fs/flat.c
else ifeq ($(FS_MODE),fat32)
SRCS += src/fs/fat32_backend.c
SRCS += src/fs/fat32.c
SRCS += src/fs/fat32_bpb.c
SRCS += src/fs/fat32_cluster.c
SRCS += src/fs/fat32_dir.c
SRCS += src/fs/fat32_lfn.c
endif
endif

ifeq ($(FS_MODE_CHECK_GOALS),)
  ifeq ($(wildcard $(AM_HOME)/Makefile),)
WORK_DIR = $(shell pwd)
clean:
	rm -rf Makefile.html $(WORK_DIR)/build/
.PHONY: clean
  else
include $(AM_HOME)/Makefile
  endif
else
include $(AM_HOME)/Makefile
endif

ifeq ($(ARCH),native)
# Only the user binaries use the AM syscall adapter. Kernel headers expect
# the native ISA selected by the Abstract Machine build.
NAVY_ISA = am_native
else
NAVY_ISA = $(ISA)
# The kernel uses the upstream errno constants but keeps its original
# word-sized syscall records. It never links the user-space libraries.
INC_PATH += include $(NAVY_HOME)/libs/libc/upstream/newlib/libc/include
.PHONY: navy-newlib-headers
navy-newlib-headers:
	@bash "$(NAVY_HOME)/scripts/runtime/newlib.sh" >/dev/null
$(OBJS): | navy-newlib-headers

# Old AM dependency files list the removed, pre-configured header tree.
# Allow make to regenerate those objects on the first build after migration.
$(NAVY_HOME)/libs/libc/include/%: ;
endif
INC_PATH += $(NAVY_HOME)/libs/libos/src $(NAVY_HOME)/libs/libos/include

NANOS_CONFIG_STAMP = $(DST_DIR)/.nanos-config

$(NANOS_CONFIG_STAMP): force
	@mkdir -p $(dir $@)
	@{ \
		printf '%s\n' 'NANOS_INIT=$(NANOS_INIT)'; \
		printf '%s\n' 'NANOS_SCHED=$(NANOS_SCHED)'; \
		printf '%s\n' 'NANOS_SCHED_STATS=$(NANOS_SCHED_STATS)'; \
		printf '%s\n' 'NANOS_NET=$(NANOS_NET)' 'NANOS_NET_TEST=$(NANOS_NET_TEST)'; \
		printf '%s\n' 'NET_TEST_PORT=$(NET_TEST_PORT)' 'NET_TEST_DNS_PORT=$(NET_TEST_DNS_PORT)'; \
		printf '%s\n' 'FS_MODE=$(FS_MODE)'; \
		printf '%s\n' 'NAVY_APPS=$(NAVY_APPS)'; \
		printf '%s\n' 'NAVY_TESTS=$(NAVY_TESTS)'; \
	} > $@.tmp
	@if ! cmp -s $@.tmp $@; then mv $@.tmp $@; else rm -f $@.tmp; fi

$(OBJS): $(NANOS_CONFIG_STAMP)

ifeq ($(NANOS_NET),1)
.PHONY: lwip-prepare
lwip-prepare:
	@$(MAKE) -s -C vendor prepare

# Headers and sources must exist before any parallel compiler job starts,
# including the first build with no checkout yet.
$(LWIP_SRCS) $(OBJS): | lwip-prepare
endif

ifeq ($(HAS_NAVY),)
files = $(RAMDISK_FILE) src/files.h src/syscall.h
# create an empty file if it does not exist
$(foreach f,$(files),$(if $(wildcard $f),, $(shell touch $f)))
else

ifneq ($(FS_MODE_CHECK_GOALS),)
  ifeq ($(wildcard $(NAVY_HOME)/libs/libos/src/syscall.h),)
  $(error $$NAVY_HOME must be a Navy-apps repo)
  endif
endif

update:
	$(MAKE) -s -C $(NAVY_HOME) ISA=$(NAVY_ISA) FS_MODE=$(FS_MODE) $(NAVY_UPDATE_APP_ARGS) ramdisk
	@ln -sf $(NAVY_HOME)/build/ramdisk.img $(RAMDISK_FILE)
ifeq ($(FS_MODE),flat)
	@ln -sf $(NAVY_HOME)/build/ramdisk.h src/files.h
else ifeq ($(FS_MODE),fat32)
	@if [ -L src/files.h ]; then rm -f src/files.h; fi
endif
	@ln -sf $(NAVY_HOME)/libs/libos/src/syscall.h src/syscall.h

.PHONY: update
endif
