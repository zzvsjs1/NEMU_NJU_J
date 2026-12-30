include $(AM_HOME)/scripts/isa/riscv.mk

ifeq ($(RV32E_A),1)
NEMU_DEFCONFIG ?= riscv32e-nanos-headless_defconfig
COMMON_CFLAGS += -march=rv32ema_zicsr -mabi=ilp32e
else
NEMU_DEFCONFIG ?= riscv32e-am-headless_defconfig
COMMON_CFLAGS += -march=rv32em_zicsr -mabi=ilp32e
endif

include $(AM_HOME)/scripts/platform/nemu.mk
CFLAGS  += -DISA_H=\"riscv/riscv.h\"
LDFLAGS += -melf32lriscv

AM_SRCS += riscv/nemu/start.S \
           riscv/nemu/cte.c \
           riscv/nemu/trap.S \
           riscv/nemu/vme.c
