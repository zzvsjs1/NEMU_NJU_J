# Run from apps/doom. The instruction fixture uses synthetic memory only.
.DEFAULT_GOAL := check
OUT ?= /tmp/navy-doom-h8

include sc55/rules.mk

CPPFLAGS += -iquote sc55 -iquote $(SC55_BACKEND)
CXXFLAGS += -std=c++23 -O2 -MMD -MP -ffunction-sections -fdata-sections
LDFLAGS += -Wl,--gc-sections

OBJECTS := $(OUT)/tests/h8_differential.o $(OUT)/sc55/navy_engine.o $(OUT)/sc55/generated/pcm.o \
           $(OUT)/$(SC55_BACKEND)/submcu.o $(OUT)/$(SC55_BACKEND)/diagnostics.o

$(OUT)/sc55/navy_engine.o: $(SC55_ENGINE_INPUTS) $(SC55_H8_INPUTS)
$(OUT)/tests/h8_differential.o: $(SC55_TIMER_HEADER)

$(OUT)/%.o: %.cpp
	@mkdir -p "$(@D)"
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) -c "$<" -o "$@"

$(OUT)/h8_differential: $(OBJECTS)
	$(CXX) $(LDFLAGS) $^ -o "$@"

.PHONY: check
check: $(OUT)/h8_differential
	"$<"

-include $(OBJECTS:.o=.d)
