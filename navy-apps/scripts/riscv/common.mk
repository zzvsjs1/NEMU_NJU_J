CROSS_COMPILE ?= riscv64-unknown-elf-
LNK_ADDR = $(if $(VME), 0x40000000, 0x83000000)
# Resolve all libos overrides before Newlib, then discard unused functions
# and data even when they share an object with a required entry point.
CFLAGS  += -fno-pic -mcmodel=medany -ffunction-sections -fdata-sections
LDFLAGS += --no-relax -Ttext-segment $(LNK_ADDR) --gc-sections
