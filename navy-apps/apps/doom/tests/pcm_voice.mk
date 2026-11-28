# From apps/doom after preparing the SC-55 sources. The fixture uses synthetic wave ROMs.
.DEFAULT_GOAL := check
OUT ?= /tmp/navy-doom-pcm-voice

include sc55/rules.mk

BACKEND := $(SC55_BACKEND)
PCM_CANDIDATE ?= sc55/generated/pcm.cpp
CPPFLAGS += -iquote sc55 -iquote $(BACKEND)
CXXFLAGS += -std=c++23 -O2 -MMD -MP -ffunction-sections -fdata-sections
LDFLAGS += -Wl,--gc-sections

# Also rename inline helpers so a linker's weak-symbol coalescing cannot make
# the reference accidentally use an optimised candidate helper.
PCM_SYMBOLS := PCM_ReadROM PCM_Init PCM_Update PCM_Write PCM_Read PCM_GetOutputFrequency PCM_GetConfig \
               sx20 addclip20 multi calc_tv eram_unpack eram_pack

$(OUT)/reference.o: $(BACKEND)/pcm.cpp
	@mkdir -p "$(@D)"
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) $(foreach f,$(PCM_SYMBOLS),-D$(f)=Reference_$(f)) -c "$<" -o "$@"

$(OUT)/candidate.o: $(PCM_CANDIDATE)
	@mkdir -p "$(@D)"
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) -c "$<" -o "$@"

$(OUT)/%.o: %.cpp
	@mkdir -p "$(@D)"
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) -c "$<" -o "$@"

OBJECTS := $(OUT)/candidate.o $(OUT)/reference.o $(OUT)/tests/pcm_voice_differential.o \
           $(OUT)/sc55/generated/mcu.o $(OUT)/$(BACKEND)/mcu_interrupt.o

$(OUT)/sc55/generated/mcu.o: $(SC55_TIMER_HEADER)

$(OUT)/pcm_voice_differential: $(OBJECTS)
	$(CXX) $(LDFLAGS) $^ -o "$@"

.PHONY: check
check: $(OUT)/pcm_voice_differential
	"$<"

-include $(OBJECTS:.o=.d)
