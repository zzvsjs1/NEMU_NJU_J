# Keep the guest language modes explicit and retain GNU C extensions used by
# low-level code and the bundled C library.
C_STANDARD ?= gnu17
CXX_STANDARD ?= c++23

# Object directories are shared across compiler invocations. Record the active
# tools and flags so changing compiler (including switching back) rebuilds every
# affected object, without recompiling an unchanged configuration.
GUEST_BUILD_CONFIG = $(DST_DIR)/.build-config

# Fingerprint executable contents without invoking the driver. Custom compiler
# wrappers (for example minirv) need not implement a safe --version operation.
guest_tool_identity = $(shell tool_path=$$(command -v $(firstword $(1))) && sha256sum "$$tool_path")

define GUEST_BUILD_CONFIG_CONTENT
CC=$(CC)
CC_ID=$(call guest_tool_identity,$(CC))
CXX=$(CXX)
CXX_ID=$(call guest_tool_identity,$(CXX))
AS=$(AS)
AS_ID=$(call guest_tool_identity,$(AS))
LD=$(LD)
LD_ID=$(call guest_tool_identity,$(LD))
AR=$(AR)
AR_ID=$(call guest_tool_identity,$(AR))
OBJDUMP=$(OBJDUMP)
SRCS=$(sort $(SRCS))
C_STANDARD=$(C_STANDARD)
CXX_STANDARD=$(CXX_STANDARD)
CFLAGS=$(CFLAGS)
CXXFLAGS=$(CXXFLAGS)
ASFLAGS=$(ASFLAGS)
LDFLAGS=$(LDFLAGS)
LDFLAGS_CXX=$(LDFLAGS_CXX)
endef

# Recursive library builds can reach the stamp concurrently. Give each recipe
# its own temporary file, then publish a complete snapshot with one rename.
.PHONY: guest-build-config-force
$(GUEST_BUILD_CONFIG): guest-build-config-force
	$(eval guest_build_config_tmp := $(shell mktemp "$(GUEST_BUILD_CONFIG).XXXXXX"))
	$(file >$(guest_build_config_tmp),$(GUEST_BUILD_CONFIG_CONTENT))
	@if ! cmp -s "$(guest_build_config_tmp)" "$@"; then mv -f "$(guest_build_config_tmp)" "$@"; else rm -f "$(guest_build_config_tmp)"; fi

# Attach the stamp to objects, not archive/link inputs: several callers pass
# all direct prerequisites to the linker or archiver through $^.
$(OBJS): $(GUEST_BUILD_CONFIG)
