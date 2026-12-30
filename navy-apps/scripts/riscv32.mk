include $(NAVY_HOME)/scripts/riscv/common.mk
CFLAGS  += -march=rv32ima_zicsr -mabi=ilp32
LDFLAGS += -melf32lriscv
