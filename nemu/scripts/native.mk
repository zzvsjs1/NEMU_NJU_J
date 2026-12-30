include $(NEMU_HOME)/scripts/git.mk
include $(NEMU_HOME)/scripts/build.mk

include $(NEMU_HOME)/tools/difftest.mk

compile_git:
	$(call git_commit, "compile")
$(BINARY):: compile_git

# Some convenient rules

override ARGS ?= --log=$(BUILD_DIR)/nemu-log.txt
override ARGS += $(ARGS_DIFF)

# Command to execute NEMU
IMG ?=
NEMU_EXEC := $(BINARY) $(ARGS) $(IMG)

run-env: $(BINARY) $(DIFF_REF_SO)

run: run-env
ifneq ($(strip $(NEMU_UPLINK)),)
	@test "$(CONFIG_DEVICE)$(CONFIG_HAS_NET)$(CONFIG_TARGET_NATIVE_ELF)" = yyy || \
	  { echo 'NEMU_UPLINK requires native NEMU with the Ethernet controller enabled' >&2; exit 1; }
	exec $(uplink) run $(uplink_options) "$$NEMU_UPLINK" -- $(NEMU_EXEC)
else
	$(NEMU_EXEC)
endif

gdb: run-env
	gdb -s $(BINARY) --args $(NEMU_EXEC)

clean-tools = $(dir $(shell find ./tools -maxdepth 2 -mindepth 2 -name "Makefile"))
$(clean-tools):
	-@$(MAKE) -s -C $@ clean
clean-tools: $(clean-tools)
clean-all: clean distclean clean-tools

.PHONY: run gdb run-env clean-tools clean-all $(clean-tools)
