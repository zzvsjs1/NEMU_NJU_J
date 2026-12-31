# Every user of FILE and _reent must agree with the runtime's layout.
CFLAGS += -ftls-model=local-exec -include $(NAVY_HOME)/libs/libos/include/navy/pthread_config.h

ifneq ($(NAVY_BUILD_GOALS),)
include $(NAVY_HOME)/scripts/runtime/versions.mk
NAVY_PREBUILT := $(if $(NAVY_CXX_PROFILE),$(NAVY_CXX_SYSROOT))
NAVY_RUNTIME_DIR := $(NAVY_HOME)/runtime/build/$(ISA)
ifneq ($(NAVY_CXX_PROFILE),)
NAVY_RUNTIME_DIR := $(or $(NAVY_CXX_BUILD_DIR),$(NAVY_HOME)/runtime/cxx/build)/$(NAVY_CXX_DIR_$(ISA))
endif
NAVY_SYSROOT := $(or $(NAVY_PREBUILT),$(NAVY_RUNTIME_DIR)/sysroot/$(NAVY_TARGET))
NAVY_MANIFEST := $(NAVY_SYSROOT)/build-manifest.txt

# Check the recipe before compiling, including when a nested make builds an
# archive directly. The script serialises writers and keeps the timestamp of
# an unchanged manifest. Explicitly supplied test sysroots are read-only.
$(NAVY_MANIFEST): FORCE
ifeq ($(NAVY_PREBUILT),)
	@CROSS_COMPILE="$(CROSS_COMPILE)" bash "$(NAVY_HOME)/scripts/runtime/build.sh" "$(BUILD_ISA)"
else
	@grep -Fxq 'runtime=$(NAVY_RUNTIME)' "$@" && grep -Fxq 'isa=$(BUILD_ISA)' "$@" && \
	  grep -Fxq 'newlib=$(NAVY_NEWLIB_REVISION)' "$@" && grep -Fxq 'gcc=$(NAVY_VERSION)' "$@" && \
	  test "$$($(CC) -dumpmachine)" = "$(NAVY_TARGET)" && test "$$($(CC) -dumpfullversion)" = "$(NAVY_VERSION)" || \
	  { echo "Incompatible Navy sysroot $(NAVY_SYSROOT)" >&2; exit 1; }
endif

$(OBJS): $(NAVY_MANIFEST)
CFLAGS += -nostdinc -isystem $(shell $(CC) -print-file-name=include) -isystem $(NAVY_SYSROOT)/include
NAVY_LIBRARIES = $(addprefix $(NAVY_SYSROOT)/lib/,libm.a libc.a libgcc.a)
NAVY_ADAPTERS = $(NAVY_HOME)/libs/libos/build/libos-$(BUILD_ISA).a

ifeq ($(NAVY_CXX_PROFILE),)
# C-profile clients can use C++ templates but do not link libstdc++.
ifneq ($(filter %.cc %.cpp,$(SRCS)),)
NAVY_CXX_HEADERS := $(shell $(CXX) -print-sysroot)/include/c++/$(NAVY_VERSION)
CXXFLAGS := -nostdinc++ -isystem $(NAVY_CXX_HEADERS) -isystem $(NAVY_CXX_HEADERS)/$(NAVY_TARGET) $(CXXFLAGS)
endif
endif

ifneq ($(MAKECMDGOALS),archive)
# Libos guards first use, stream allocation and walks of the shared FILE table.
LDFLAGS += --wrap=__sfp --wrap=_fwalk_sglue --wrap=__sinit
# Resolve OS adapters before Newlib can select its fallback definitions.
NAVY_LINK_ADAPTERS = --whole-archive $(NAVY_ADAPTERS) --no-whole-archive
endif
endif
