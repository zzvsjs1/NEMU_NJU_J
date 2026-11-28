# From apps/doom after preparing the pinned SC-55 sources. No firmware ROMs required.
.DEFAULT_GOAL := check
OUT ?= /tmp/navy-doom-firmware-timing

include sc55/rules.mk

BACKEND := $(SC55_BACKEND)
CPPFLAGS += -iquote sc55 -iquote $(BACKEND)
CXXFLAGS += -std=c++23 -O2 -MMD -MP -ffunction-sections -fdata-sections
LDFLAGS += -Wl,--gc-sections
TIMER_API := Init Reset NotifyRomsetChange WriteFRT ReadFRT WriteTMR ReadTMR Clock

$(OUT)/reference_timer.o: $(SC55_TIMER_SOURCE) $(SC55_TIMER_HEADER)
	@mkdir -p "$(@D)"
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) $(foreach f,$(TIMER_API),-DTIMER_$(f)=Reference_$(f)) -c "$<" -o "$@"

$(OUT)/%.o: %.cpp
	@mkdir -p "$(@D)"
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) -c "$<" -o "$@"

TIMER_OBJECTS := $(OUT)/reference_timer.o $(OUT)/sc55/navy_timer.o $(OUT)/$(BACKEND)/mcu_interrupt.o $(OUT)/sc55/generated/mcu.o

$(OUT)/timer_differential: $(OUT)/tests/timer_differential.o $(TIMER_OBJECTS)
	$(CXX) $(LDFLAGS) $^ -o "$@"

SLEEP_OBJECTS := $(OUT)/sc55/navy_sleep.o $(OUT)/sc55/navy_timer.o $(OUT)/sc55/generated/mcu.o \
                $(addprefix $(OUT)/$(BACKEND)/,$(addsuffix .o,diagnostics mcu_interrupt mcu_opcodes pcm submcu))

$(OUT)/sleep_differential: $(OUT)/tests/sleep_differential.o $(SLEEP_OBJECTS)
	$(CXX) $(LDFLAGS) $^ -o "$@"

$(OUT)/sc55/navy_timer.o: $(SC55_TIMER_HEADER) $(SC55_TIMER_SOURCE)
$(OUT)/sc55/navy_sleep.o $(OUT)/sc55/generated/mcu.o \
$(OUT)/tests/timer_differential.o $(OUT)/tests/sleep_differential.o: $(SC55_TIMER_HEADER)

.PHONY: check timer sleep
check: timer sleep
sleep: $(OUT)/sleep_differential
	"$<"

timer: $(OUT)/timer_differential
	"$<"

-include $(TIMER_OBJECTS:.o=.d) $(SLEEP_OBJECTS:.o=.d) $(OUT)/tests/timer_differential.d $(OUT)/tests/sleep_differential.d
