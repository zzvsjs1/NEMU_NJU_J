NAME = NavyMusicPlayer
SRCS = main.cpp input.cpp view.cpp canvas.cpp assets/font.S session.cpp browser.c player.c pcm.c wav.c flac.c
LIBS += libminiSDL libscore libflac
INC_PATH += $(NAVY_HOME)/libs/libflac/repo/include
LIB_DEP += libndl # NDL.h for mouse opt-in, linked through libminiSDL
include $(NAVY_HOME)/Makefile

# A fresh checkout fetches the public headers while building the library.
$(DST_DIR)/flac.o: | $(NAVY_HOME)/libs/libflac/build/libflac-$(BUILD_ISA).a

$(DST_DIR)/assets/font.o: assets/dm-sans.4bpp assets/noto.2bpp assets/OFL.txt assets/COPYING.Xiph
