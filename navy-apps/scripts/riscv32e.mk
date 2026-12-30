include $(NAVY_HOME)/scripts/riscv/common.mk
CFLAGS  += -march=rv32ema_zicsr -mabi=ilp32e
LDFLAGS += -melf32lriscv
