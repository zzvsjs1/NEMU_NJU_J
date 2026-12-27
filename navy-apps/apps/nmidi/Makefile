NAME = nmidi
SRCS = main.cpp input.cpp view.cpp canvas.cpp assets/font.S session.cpp browser.c player.c
LIBS += libminiSDL libscore
LIB_DEP += libndl # NDL.h for mouse opt-in, linked through libminiSDL
include $(NAVY_HOME)/Makefile

$(DST_DIR)/assets/font.o: assets/dm-sans.4bpp assets/noto.2bpp assets/OFL.txt
