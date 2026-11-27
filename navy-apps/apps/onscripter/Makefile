REPO_PATH = repo
MOUSE_PATCH = $(abspath patch/mouse.diff)
ARROW_PATCH = $(abspath patch/arrow.diff)
ifeq ($(wildcard $(REPO_PATH)/include/ONScripter.h),)
  $(shell git clone --depth=1 git@github.com:zzvsjs1/onscripter-navy.git $(REPO_PATH))
endif

# The arrow builds on the mouse overlay already shipped by newer upstream
# checkouts. Older checkouts need the original Navy mouse patch first.
ifeq ($(shell cd $(REPO_PATH) && git apply --reverse --check $(ARROW_PATCH) 2>/dev/null && echo yes),)
  ifeq ($(shell cd $(REPO_PATH) && git apply --check $(ARROW_PATCH) 2>/dev/null && echo yes),)
    ifeq ($(shell cd $(REPO_PATH) && git apply $(MOUSE_PATCH) && echo yes),)
      $(error failed to apply ONScripter mouse patch: $(MOUSE_PATCH))
    endif
  endif
  ifeq ($(shell cd $(REPO_PATH) && git apply $(ARROW_PATCH) && echo yes),)
    $(error failed to apply ONScripter arrow patch: $(ARROW_PATCH))
  endif
endif

NAME = onscripter
SRCS = $(shell find $(REPO_PATH)/src/ -name "*.cpp")
INC_PATH = $(REPO_PATH)/include
LIBS += libminiSDL libSDL_ttf libSDL_image libSDL_mixer
include $(NAVY_HOME)/Makefile

init:;
.PHONY: init
