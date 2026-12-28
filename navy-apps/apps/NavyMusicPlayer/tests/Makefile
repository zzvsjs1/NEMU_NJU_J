# Host-only checks. The sequencer and playback logic use the real Navy sources.
.DEFAULT_GOAL := check
LIBS_DIR = ../../../libs
SCORE = $(LIBS_DIR)/libscore
FLAC = $(LIBS_DIR)/libflac
FLAC_LIB = $(FLAC)/build/libflac-native.a
FLAGS = -Wall -Wextra -Werror -O2 -g $(SANITIZE)
CPPFLAGS += -I$(SCORE)/include -I$(LIBS_DIR)/libminiSDL/include -I$(LIBS_DIR)/libos/include
CPPFLAGS += -I$(LIBS_DIR)/libndl/include -I$(FLAC)/repo/include
CFLAGS += -std=gnu17 $(FLAGS)
CXXFLAGS += -std=c++17 $(FLAGS)
LDLIBS += $(SANITIZE)
CHECKS = browser browser-native score doom-score player session view

.PHONY: check
check: $(addprefix build/,$(CHECKS))
	@set -e; for test in $^; do "$$test"; done

build:
	@mkdir -p $@

build/score.o: $(SCORE)/src/navy_score.c $(SCORE)/include/navy_score.h | build
	$(CC) $(CPPFLAGS) $(CFLAGS) -c $< -o $@

build/browser.o: ../browser.c ../browser.h | build
	$(CC) $(CPPFLAGS) $(CFLAGS) -c $< -o $@

# Build the same pinned decoder on the host. Recursive make inherits -j.
.PHONY: force-flac
$(FLAC_LIB): force-flac
	$(MAKE) -s -C $(FLAC) NAVY_HOME=$(abspath ../../..) ISA=native NAVY_RUNTIME=legacy archive

build/flac.o: ../flac.c ../pcm.h ../browser.h | build $(FLAC_LIB)
	$(CC) $(CPPFLAGS) $(CFLAGS) -c $< -o $@

build/pcm.o: ../pcm.c ../pcm.h ../browser.h | build
	$(CC) $(CPPFLAGS) $(CFLAGS) -c $< -o $@

build/wav.o: ../wav.c ../pcm.h ../browser.h | build
	$(CC) $(CPPFLAGS) $(CFLAGS) -c $< -o $@

build/player.o: ../player.c ../player.h ../pcm.h ../browser.h $(SCORE)/include/navy_score.h $(LIBS_DIR)/libos/include/sys/synth.h | build
	$(CC) $(CPPFLAGS) $(CFLAGS) -D__ISA_NATIVE__ -c $< -o $@

build/browser: browser_test.c build/browser.o
	$(CC) $(CPPFLAGS) $(CFLAGS) $^ $(LDLIBS) -o $@

build/browser-native: browser_test.c ../browser.c ../browser.h | build
	$(CC) $(CPPFLAGS) $(CFLAGS) -D__ISA_NATIVE__ $(filter %.c,$^) $(LDLIBS) -o $@

build/score: score_test.c build/score.o
	$(CC) $(CPPFLAGS) $(CFLAGS) $^ $(LDLIBS) -o $@

build/doom-score: ../../doom/tests/navy_score_test.c build/score.o
	$(CC) $(CPPFLAGS) $(CFLAGS) $^ $(LDLIBS) -o $@

PCM = build/pcm.o build/wav.o build/flac.o $(FLAC_LIB)
build/player: player_test.c flac_fixture.h build/player.o build/score.o build/browser.o $(PCM)
	$(CC) $(CPPFLAGS) $(CFLAGS) -D__ISA_NATIVE__ $(filter-out %.h,$^) -Wl,--wrap=open,--wrap=close,--wrap=read,--wrap=__read_chk,--wrap=write,--wrap=ioctl $(LDLIBS) -o $@

SESSION = wav_fixture.h flac_fixture.h ../session.cpp ../session.h ../player.h ../browser.h ../pcm.h build/browser.o build/player.o build/score.o $(PCM)
build/session: session_test.cpp $(SESSION)
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) $(filter-out %.h,$^) -Wl,--wrap=player_play,--wrap=opendir $(LDLIBS) -o $@

build/video.o: $(LIBS_DIR)/libminiSDL/src/video.c | build
	$(CC) $(CPPFLAGS) $(CFLAGS) -ffunction-sections -c $< -o $@

build/font.o: ../assets/font.S ../assets/dm-sans.4bpp ../assets/noto.2bpp ../assets/OFL.txt ../assets/COPYING.Xiph | build
	$(CC) -Wa,-I.. -c $< -o $@

build/view: view_test.cpp ../view.cpp ../input.cpp ../view.h ../canvas.h ../canvas.cpp $(SESSION) build/font.o build/video.o
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) $(filter-out %.h,$^) -Wl,--gc-sections $(LDLIBS) -o $@
