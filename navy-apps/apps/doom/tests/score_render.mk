# From apps/doom, after preparing the SC-55 sources and firmware:
#   make -f tests/score_render.mk check
.DEFAULT_GOAL := check
OUT ?= /tmp/navy-doom-score-render
IWAD ?= game/DOOM.WAD
ROM_DIR ?= $(CURDIR)/game/sc55

# The reference is the supplied IWAD's D_E1M1 played through the pinned MK1
# firmware. Override this hash when deliberately comparing a different score.
PCM_SHA256 ?= 7fcee952b3fba925068bc52b0d404eb766c76de9c891737575160b88f64a1fb7

include sc55/rules.mk

vpath navy_score.c ../../libs/libscore/src
SRCS += navy_score.c tests/score_render_test.c
OBJECTS := $(addprefix $(OUT)/,$(addsuffix .o,$(basename $(SRCS))))
CPPFLAGS += -I../../libs/libscore/include -iquote sc55 -iquote $(SC55_BACKEND) -DNAVY_SC55_ROM_DIR='"$(ROM_DIR)"'
CFLAGS += -std=c11 -O2 -MMD -MP
CXXFLAGS += -std=c++23 -O2 -MMD -MP

$(OUT)/sc55/navy_engine.o: $(SC55_ENGINE_INPUTS) $(SC55_H8_INPUTS)

$(OUT)/%.o: %.c
	@mkdir -p "$(@D)"
	$(CC) $(CPPFLAGS) $(CFLAGS) -c "$<" -o "$@"

$(OUT)/%.o: %.cpp
	@mkdir -p "$(@D)"
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) -c "$<" -o "$@"

$(OUT)/score_render: $(OBJECTS)
	$(CXX) $(LDFLAGS) $^ -lm -o "$@"

.PHONY: check
check: $(OUT)/score_render
	"$<" "$(IWAD)" "$(OUT)/e1m1.s16le"
	printf '%s  %s\n' "$(PCM_SHA256)" "$(OUT)/e1m1.s16le" | sha256sum -c -

-include $(OBJECTS:.o=.d)
