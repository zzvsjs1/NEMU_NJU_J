NAVY_CXX_SYSROOT ?= $(NAVY_HOME)/runtime/cxx/build/pthread/sysroot/riscv64-unknown-elf
export NAVY_CXX_SYSROOT
NAVY_CXX_VERSION = 16.1.0
NAVY_CXX_ADAPTER = $(NAVY_HOME)/runtime/cxx/build/navy-cxx-$(BUILD_ISA).a
NAVY_CXX_CRT_BEGIN = $(NAVY_CXX_SYSROOT)/lib/navy-crtbegin.o
NAVY_CXX_CRT_END = $(NAVY_CXX_SYSROOT)/lib/crtend.o
NAVY_CXX_LIBRARIES = $(addprefix $(NAVY_CXX_SYSROOT)/lib/,libstdc++.a libm.a libc.a libgcc.a)
NAVY_CXX_OWNED_ARCHIVES = $(NAVY_HOME)/libs/libos/build/libos-$(BUILD_ISA).a $(NAVY_CXX_ADAPTER)
# Resolve OS adapters before an archive scan can select Newlib's optional
# fallbacks. A group rescan alone does not establish ownership of these symbols.
NAVY_CXX_LINK_ADAPTERS = --whole-archive $(NAVY_CXX_OWNED_ARCHIVES) --no-whole-archive

# Cleanup must also work before a sysroot has been built, with no cross compiler
# available and regardless of the ISA selected in the user's environment.
ifneq ($(NAVY_BUILD_GOALS),)
ifeq ($(wildcard $(NAVY_CXX_SYSROOT)/build-manifest.txt),)
  $(error missing Navy C++ sysroot; run bash tools/build-navy-cxx-runtime.sh from the repository root)
endif

# Reject an override pointing at the former single-thread sysroot.
ifeq ($(shell grep -Fxq 'runtime=cxx-pthread' "$(NAVY_CXX_SYSROOT)/build-manifest.txt" && echo yes),)
  $(error NAVY_CXX_SYSROOT requires a threaded Navy C++ sysroot)
endif

ifneq ($(filter libc compiler-rt,$(NAME) $(LIBS) $(LIB_DEP) $(LIBS_INC)),)
  $(error the C++ runtime supplies its own libc and compiler support libraries)
endif

ifneq ($(shell $(CXX) -dumpfullversion),$(NAVY_CXX_VERSION))
  $(error the C++ sysroot requires its matching GCC $(NAVY_CXX_VERSION) compiler)
endif

# Header and symbol ownership travel together. Do not let the compiler search
# its default multilib's C++ headers or the separate Navy C runtime headers.
CFLAGS := $(filter-out -fno-asynchronous-unwind-tables,$(CFLAGS))
CFLAGS += -D__NAVY_CXX_RUNTIME__ -nostdinc \
          -isystem $(shell $(CC) -print-file-name=include) \
          -isystem $(NAVY_CXX_SYSROOT)/include \
          -fexceptions -funwind-tables -mno-relax -mstrict-align
# C++ forwarding headers use include_next to reach their C counterparts. Their
# search directories therefore precede the C directories inherited in CFLAGS.
CXXFLAGS := -nostdinc++ -frtti -fexceptions \
            -isystem $(NAVY_CXX_SYSROOT)/include/c++/$(NAVY_CXX_VERSION) \
            -isystem $(NAVY_CXX_SYSROOT)/include/c++/$(NAVY_CXX_VERSION)/riscv64-unknown-elf \
            -isystem $(NAVY_CXX_SYSROOT)/include/c++/$(NAVY_CXX_VERSION)/backward $(CXXFLAGS)

# The CRT reference is weak. Explicit extraction makes the unwinder registry
# available before any global constructor, including priority constructors.
# Drain the current thread's C++ TLS before Newlib starts process callbacks.
# This covers return from main and explicit std::exit in any thread.
LDFLAGS += -u __register_frame_info --wrap=exit
$(OBJS): $(NAVY_CXX_SYSROOT)/build-manifest.txt
endif
