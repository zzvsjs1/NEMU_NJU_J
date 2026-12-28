# The cached interpreter uses the same gated MCU and upstream opcode handlers.
SC55_H8_INPUTS := sc55/generated/mcu_h8.cpp sc55/generated/h8_opcodes.cpp

sc55/generated/mcu_h8.cpp: sc55/generated/mcu_gated.cpp sc55/h8_mcu.patch
sc55/generated/h8_opcodes.cpp: $(SC55_BACKEND)/mcu_opcodes.cpp sc55/h8_opcodes.patch

$(SC55_H8_INPUTS):
	@mkdir -p "$(@D)"
	@set -e; tmp=$$(mktemp "$@.XXXXXX"); trap 'rm -f "$$tmp"' EXIT; \
	  patch --batch --fuzz=0 -s -o "$$tmp" "$<" < "$(word 2,$^)"; mv -f "$$tmp" "$@"
