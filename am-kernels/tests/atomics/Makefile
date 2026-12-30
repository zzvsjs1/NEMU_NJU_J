NAME = nemu-atomics
SRCS = main.c riscv.c
ifeq ($(ARCH),riscv32e-nemu)
ifneq ($(RV32E_A),1)
SRCS = main.c
endif
endif

include $(AM_HOME)/Makefile

# The RV32E+A preset enables atomics in AM itself. For the other targets
# only the probe needs to change the baseline compiler flags.
ifeq ($(ARCH),riscv32-nemu)
CFLAGS += -march=rv32ima_zicsr
else ifeq ($(ARCH),riscv64-nemu)
CFLAGS += -march=rv64ima_zicsr_zifencei
endif
