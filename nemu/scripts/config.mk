COLOR_RED := $(shell echo "\033[1;31m")
COLOR_END := $(shell echo "\033[0m")

ifeq ($(wildcard .config),)
$(warning $(COLOR_RED)Warning: .config does not exist!$(COLOR_END))
$(warning $(COLOR_RED)To build the project, first run 'make menuconfig'.$(COLOR_END))
endif

Q            := @
KCONFIG_PATH := $(NEMU_HOME)/tools/kconfig
FIXDEP_PATH  := $(NEMU_HOME)/tools/fixdep
Kconfig      := $(NEMU_HOME)/Kconfig
rm-distclean += include/generated include/config .config .config.old
silent := -s

CONF   := $(KCONFIG_PATH)/build/conf
MCONF  := $(KCONFIG_PATH)/build/mconf
FIXDEP := $(FIXDEP_PATH)/build/fixdep

$(CONF):
	$(Q)$(MAKE) $(silent) -C $(KCONFIG_PATH) NAME=conf

$(MCONF):
	$(Q)$(MAKE) $(silent) -C $(KCONFIG_PATH) NAME=mconf

$(FIXDEP):
	$(Q)$(MAKE) $(silent) -C $(FIXDEP_PATH)

menuconfig: $(MCONF) $(CONF) $(FIXDEP)
	$(Q)$(MCONF) $(Kconfig)
	$(Q)$(CONF) $(silent) --syncconfig $(Kconfig)

syncconfig: $(CONF) $(FIXDEP)
	$(Q)$< $(silent) --syncconfig $(Kconfig)

savedefconfig: $(CONF)
	$(Q)$< $(silent) --$@=configs/defconfig $(Kconfig)

%defconfig: $(CONF) $(FIXDEP)
	$(Q)$< $(silent) --defconfig=configs/$@ $(Kconfig)
	$(Q)$< $(silent) --syncconfig $(Kconfig)

.PHONY: menuconfig syncconfig savedefconfig defconfig

.PHONY: sdcard-image
sdcard-image:
ifeq ($(CONFIG_HAS_SDCARD),y)
	@python3 -B "$${NAVY_HOME:-../navy-apps}/scripts/mksdcard.py" include/config/auto.conf
else
	@echo 'Enable the SD card controller in menuconfig first.' >&2; exit 1
endif

# Help text used by make help
help:
	@echo  '  menuconfig	  - Update current config utilising a menu based program'
	@echo  '  net-list        - List dedicated Ethernet candidates for a bridged TAP'
	@echo  '  net-up eth1     - Connect a spare Ethernet port to a new bridge and TAP'
	@echo  '  net-status      - Show the bridge, TAP and uplink'
	@echo  '  net-down        - Detect and remove the dedicated NEMU network'
	@echo  '  run NEMU_UPLINK=eth1 - Use a dedicated port for this run and clean up on exit'
	@echo  '  sdcard-image    - Create a new FAT32 SD image, optionally populated from SDCARD_SRC'
	@echo  '  syncconfig	  - Regenerate generated config files from .config'
	@echo  '  savedefconfig   - Save current config as configs/defconfig (minimal config)'

distclean: clean
	-@rm -rf $(rm-distclean)

.PHONY: help distclean

define call_fixdep
	@$(FIXDEP) $(1) $(2) unused > $(1).tmp
	@mv $(1).tmp $(1)
endef
