REPO_PATH = repo
DOOM_DIR = $(REPO_PATH)/doomgeneric
DOOM_GAME_DIR = game
DOOM_WAD = $(DOOM_GAME_DIR)/DOOM.WAD
DOOM_FSIMG_DIR = $(NAVY_HOME)/fsimg/share/games/doom

ifeq ($(wildcard $(DOOM_DIR)/doomgeneric.h),)
  $(shell git clone --depth=1 git@github.com:zzvsjs1/doomgeneric.git $(REPO_PATH))
endif

NAME = doom
EXCLUDED_SRCS = \
  $(DOOM_DIR)/doomgeneric_sdl.c \
  $(DOOM_DIR)/doomgeneric_xlib.c \
  $(DOOM_DIR)/doomgeneric_win.c \
  $(DOOM_DIR)/doomgeneric_osx.c \
  $(DOOM_DIR)/doomgeneric_fb.c \
  $(DOOM_DIR)/doomgeneric_allegro.c \
  $(DOOM_DIR)/doomgeneric_emscripten.c \
  $(DOOM_DIR)/doomgeneric_linuxvt.c \
  $(DOOM_DIR)/doomgeneric_soso.c \
  $(DOOM_DIR)/doomgeneric_sosox.c \
  $(DOOM_DIR)/i_sdlsound.c \
  $(DOOM_DIR)/i_sdlmusic.c \
  $(DOOM_DIR)/i_allegromusic.c \
  $(DOOM_DIR)/i_allegrosound.c

# Keep the imported Doom checkout pristine. Build the adapted DMX sound driver
# from its source so cache ownership and the game's positional mixing stay in sync.
NAVY_SFX_SRC = build/navy_i_sdlsound.c
SRCS = $(filter-out $(EXCLUDED_SRCS),$(wildcard $(DOOM_DIR)/*.c)) $(NAVY_SFX_SRC)
INC_PATH += $(DOOM_DIR) .
CFLAGS += -DFEATURE_SOUND
LIBS += libminiSDL libSDL_mixer

# Probe /dev/sc55 at runtime. Only NEMU needs the chip sources and ROMs.
DOOM_SC55 ?= 1

ifeq ($(DOOM_SC55),1)
  # Use the RV64 C++ sysroot for floating-point timedemo output when available.
  # The C device client also builds with the regular Navy runtime.
  DOOM_CXX_SYSROOT = $(or $(NAVY_CXX_SYSROOT),$(NAVY_HOME)/runtime/cxx/build/pthread/sysroot/riscv64-unknown-elf)
  ifneq ($(and $(filter riscv64,$(ISA)),$(wildcard $(DOOM_CXX_SYSROOT)/build-manifest.txt)),)
    NAVY_RUNTIME := cxx-pthread
  endif
  LIBS += libscore
  SRCS += navy_music.c navy_sc55_device.c
else
  SRCS += navy_music_stub.c
endif

include $(NAVY_HOME)/Makefile

$(NAVY_SFX_SRC): $(DOOM_DIR)/i_sdlsound.c i_sdlsound.patch
	@mkdir -p $(@D)
	@patch --batch --fuzz=0 -s -o $@.tmp $< < i_sdlsound.patch
	@mv $@.tmp $@

install-file:
	@if [ ! -f "$(DOOM_WAD)" ]; then \
		echo "error: missing DOOM WAD: $(abspath $(DOOM_WAD))" >&2; \
		exit 1; \
	fi
	@mkdir -p "$(DOOM_FSIMG_DIR)"
	@cp "$(DOOM_WAD)" "$(DOOM_FSIMG_DIR)/doom.wad"

install: install-file

init:;

.PHONY: install-file init
