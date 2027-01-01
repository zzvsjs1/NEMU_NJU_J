ifneq ($(NAVY_BUILD_GOALS),)
NAVY_CXX_ADAPTER = $(NAVY_HOME)/runtime/cxx/build/navy-cxx-$(BUILD_ISA).a
NAVY_CXX_CRT_BEGIN = $(NAVY_SYSROOT)/lib/navy-crtbegin.o
NAVY_CXX_CRT_END = $(NAVY_SYSROOT)/lib/crtend.o
NAVY_LIBRARIES := $(NAVY_SYSROOT)/lib/libstdc++.a $(NAVY_LIBRARIES)
NAVY_ADAPTERS += $(NAVY_CXX_ADAPTER)

CFLAGS := $(filter-out -fno-asynchronous-unwind-tables,$(CFLAGS))
CFLAGS += -D__NAVY_CXX_RUNTIME__ -fexceptions -funwind-tables -mno-relax -mstrict-align
# C++ forwarding headers use include_next to reach their C counterparts.
NAVY_CXX_HEADERS := $(NAVY_SYSROOT)/include/c++/$(NAVY_VERSION)
CXXFLAGS := -nostdinc++ -frtti -fexceptions \
            -isystem $(NAVY_CXX_HEADERS) -isystem $(NAVY_CXX_HEADERS)/$(NAVY_TARGET) \
            -isystem $(NAVY_CXX_HEADERS)/backward $(CXXFLAGS)
# Newlib supplies both C11 functions. The bare-metal libstdc++ configure
# checks cannot link a guest executable to expose them in <cstdlib>.
CXXFLAGS += -D_GLIBCXX_HAVE_AT_QUICK_EXIT=1 -D_GLIBCXX_HAVE_QUICK_EXIT=1

# The CRT reference is weak. Explicit extraction makes the unwinder registry
# available before even priority constructors. Drain C++ TLS before callbacks.
LDFLAGS += -u __register_frame_info --wrap=exit
endif
