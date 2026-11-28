# The ROMs are opened on demand. Only the explicitly prepared source files
# determine whether the host can build the backend, including on offline builds.
SC55_DOOM := $(abspath $(NEMU_HOME)/../navy-apps/apps/doom)
SC55_SETUP_INPUTS := $(addprefix $(SC55_DOOM)/sc55/,upstream/src/backend/mcu.cpp generated/mcu.cpp generated/unscramble.cpp generated/roms.inc)
SC55_PREPARED := $(if $(filter-out $(wildcard $(SC55_SETUP_INPUTS)),$(SC55_SETUP_INPUTS)),0,1)
SC55_OUT := $(OBJ_DIR)/sc55
SC55_STAMP := $(SC55_OUT)/prepared-$(SC55_PREPARED)

# Changing backend availability must also rebuild the MMIO controller when
# switching back to a configuration that has already been built.
$(SC55_STAMP):
	@mkdir -p $(@D)
	@rm -f $(SC55_OUT)/prepared-0 $(SC55_OUT)/prepared-1
	@touch $@

$(OBJ_DIR)/src/device/sc55.o: private CFLAGS += -DNEMU_SC55_PREPARED=$(SC55_PREPARED)
$(OBJ_DIR)/src/device/sc55.o: $(SC55_STAMP)

ifeq ($(SC55_PREPARED),1)
ARCHIVES += $(SC55_OUT)/libsc55.a

# Let the core's own makefile track its generated sources and includes.
.PHONY: sc55-check
$(SC55_OUT)/libsc55.a: sc55-check
	@$(MAKE) -s -C "$(SC55_DOOM)" -f sc55/host.mk OUT="$(SC55_OUT)" CC="$(CC)" CXX="$(CXX)" "$@"
endif
