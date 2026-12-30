# Auto-detect the optional native gateway. A dependency-free build still
# provides the MMIO probe and loopback, including on machines without pkg-config.
PKG_CONFIG ?= pkg-config
SLIRP_FOUND := $(shell $(PKG_CONFIG) --exists 'slirp >= 4.7' 2>/dev/null && echo 1 || echo 0)
NEMU_SLIRP ?= $(SLIRP_FOUND)
SLIRP_BUILD_ID := disabled

# Linux TAP uses only kernel interfaces and is independent of libslirp.
ifeq ($(shell uname -s),Linux)
CXXSRC += src/device/net-tap.cc
$(OBJ_DIR)/src/device/net.o: private override CXXFLAGS += -DNEMU_HAS_TAP=1
endif

ifeq ($(NEMU_SLIRP),1)
ifneq ($(SLIRP_FOUND),1)
$(error NEMU_SLIRP=1 requires pkg-config and libslirp >= 4.7)
endif
CXXSRC += src/device/net-slirp.cc
$(OBJ_DIR)/src/device/net.o: private override CXXFLAGS += -DNEMU_HAS_SLIRP=1
$(OBJ_DIR)/src/device/net-slirp.o: private override CXXFLAGS += $(shell $(PKG_CONFIG) --cflags slirp)
LIBS += $(shell $(PKG_CONFIG) --libs slirp)
SLIRP_BUILD_ID := $(shell { $(PKG_CONFIG) --modversion slirp; $(PKG_CONFIG) --cflags --libs slirp; } | cksum | cut -d' ' -f1)
else ifneq ($(NEMU_SLIRP),0)
$(error NEMU_SLIRP must be 0 or 1)
endif

# A change of installation can also change the poll API. Invalidate both
# objects when switching prefixes, versions or back to a previous setting.
NET_STAMP := $(OBJ_DIR)/net/slirp-$(SLIRP_BUILD_ID)
$(NET_STAMP):
	@mkdir -p $(@D)
	@rm -f $(@D)/slirp-*
	@touch $@

$(OBJ_DIR)/src/device/net.o $(OBJ_DIR)/src/device/net-slirp.o: $(NET_STAMP)
