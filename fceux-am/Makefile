NAME = fceux

ROM_PATH = nes
ROM_CATALOGUE = $(ROM_PATH)/gen/rom-catalogue.h
ROM_IMAGES = $(ROM_PATH)/gen/roms.h
SRCS = $(shell find -L src/ -name "*.c" -o -name "*.cpp")

INC_PATH  = $(ROM_PATH)/gen/
CFLAGS    = -DPSS_STYLE=1
USE_BUILTIN_ROMS = 0

ifneq ($(ARCH),native)
ifneq ($(strip $(NAVY_HOME)),)
ifneq ($(abspath $(AM_HOME)),$(abspath $(NAVY_HOME)))
USE_BUILTIN_ROMS = 1
endif
else
USE_BUILTIN_ROMS = 1
endif
endif

ifeq ($(USE_BUILTIN_ROMS),1)
# Navy and native open ROM files. Only bare-metal AM embeds the game data.
CFLAGS   += -D__NO_FILE_SYSTEM__
endif

include $(AM_HOME)/Makefile

$(DST_DIR)/src/drivers/sdl/rom-menu.o: $(ROM_CATALOGUE)
ifeq ($(USE_BUILTIN_ROMS),1)
$(DST_DIR)/src/emufile.o: $(ROM_CATALOGUE) $(ROM_IMAGES)
rom: $(ROM_IMAGES)
endif

# Let Python enumerate filenames (including spaces and Make metacharacters).
# The generator preserves timestamps when the directory's contents are unchanged.
.PHONY: rom FORCE
rom: $(ROM_CATALOGUE)
$(ROM_CATALOGUE): FORCE
	@cd $(ROM_PATH) && python3 build-roms.py
$(ROM_IMAGES): FORCE
	@cd $(ROM_PATH) && python3 build-roms.py --embed

clean: myclean

myclean:
	-rm -rf ./nes/gen
