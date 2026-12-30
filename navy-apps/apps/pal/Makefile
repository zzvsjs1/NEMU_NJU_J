REPO_PATH = repo
ifeq ($(wildcard repo/include/palcommon.h),)
  $(shell mkdir -p $(NAVY_HOME)/fsimg/share/games)
  $(shell git clone --depth=1 git@github.com:zzvsjs1/pal-navy.git $(REPO_PATH))
endif

NAME = pal
# Keep PAL's checkout intact. The menu updates flags read by the audio callback.
PAL_AUDIO = $(REPO_PATH)/src/sound/audio.c
NAVY_AUDIO = build/$(BUILD_ISA)/navy_audio.c
SRCS = $(filter-out $(PAL_AUDIO),$(shell find $(REPO_PATH)/src/ -name "*.c" -or -name "*.cpp")) $(NAVY_AUDIO)
INC_PATH = $(REPO_PATH)/include
LIBS += libminiSDL libfixedptc
include $(NAVY_HOME)/Makefile

$(NAVY_AUDIO): $(PAL_AUDIO) audio-lock.patch
	@mkdir -p $(@D)
	@patch --batch --fuzz=0 -s -o $@.tmp $< < audio-lock.patch
	@mv $@.tmp $@

install: install-file
init:;

install-file:
	ln -sf -T $(abspath $(REPO_PATH)/data) $(NAVY_HOME)/fsimg/share/games/pal

.PHONY: install-file init
