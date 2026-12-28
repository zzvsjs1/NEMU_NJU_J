# Include before the Navy application Makefile, only for SC-55 builds.
SC55_BACKEND := sc55/upstream/src/backend
SC55_CHIPS := diagnostics submcu
SRCS += sc55/navy_engine.cpp sc55/generated/pcm.cpp sc55/generated/unscramble.cpp \
        $(addprefix $(SC55_BACKEND)/,$(addsuffix .cpp,$(SC55_CHIPS))) \
        $(SC55_BACKEND)/sha/sha224-256.c

# Keep the backend's configuration and headers private to these translation units.
$(CURDIR)/build/$(ISA)-cxx/sc55/%.o: private CXXFLAGS += -iquote sc55 -iquote $(SC55_BACKEND)
$(addprefix $(CURDIR)/build/$(ISA)-cxx/sc55/,navy_engine.o generated/pcm.o): private CXXFLAGS += -O3

# Generate the Navy adaptations from the selected backend. Consumers of the
# timer must compile against the same extended layout, including test oracles.
SC55_TIMER_HEADER := sc55/generated/mcu_timer.h
SC55_TIMER_SOURCE := sc55/generated/mcu_timer.cpp
SC55_GATED_MCU := sc55/generated/mcu_gated.cpp
SC55_ENGINE_INPUTS := $(SC55_TIMER_HEADER) $(SC55_TIMER_SOURCE) $(SC55_GATED_MCU)

sc55/generated/pcm.cpp: $(SC55_BACKEND)/pcm.cpp sc55/pcm.patch
$(SC55_TIMER_HEADER): $(SC55_BACKEND)/mcu_timer.h sc55/mcu_timer.h.patch
$(SC55_GATED_MCU): sc55/generated/mcu.cpp sc55/mcu_gated.cpp.patch

sc55/generated/pcm.cpp $(SC55_TIMER_HEADER) $(SC55_GATED_MCU):
	@mkdir -p "$(@D)"
	@set -e; tmp=$$(mktemp "$@.XXXXXX"); trap 'rm -f "$$tmp"' EXIT; \
	  patch --batch --fuzz=0 -s -o "$$tmp" "$<" < "$(word 2,$^)"; mv -f "$$tmp" "$@"

# The original implementation includes its layout with a quoted include.
# Place a verbatim copy next to the generated header for both timer builds.
$(SC55_TIMER_SOURCE): $(SC55_BACKEND)/mcu_timer.cpp
	@mkdir -p "$(@D)"
	@set -e; tmp=$$(mktemp "$@.XXXXXX"); trap 'rm -f "$$tmp"' EXIT; cp "$<" "$$tmp"; mv -f "$$tmp" "$@"

include sc55/h8_rules.mk

# Check a prospective upstream revision in the setup script's staging area.
.PHONY: sc55-prepare
sc55-prepare: $(SC55_ENGINE_INPUTS) $(SC55_H8_INPUTS) sc55/generated/pcm.cpp

$(CURDIR)/build/$(ISA)-cxx/sc55/navy_engine.o: $(SC55_ENGINE_INPUTS) $(SC55_H8_INPUTS)
