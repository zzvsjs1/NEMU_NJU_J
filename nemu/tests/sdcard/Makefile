# Build against the real device API without depending on the user's .config.
SD_TEST_FLAGS = -std=gnu11 -Wall -Wextra -Werror -Wno-unused-parameter $(CFLAGS) \
  -I"$$work" -I../../include -DCONFIG_ISA_riscv=1 -DCONFIG_SDCARD_CTL_MMIO=0xa3000000u
SD_TEST_SRCS = test_sdcard.c ../../src/device/sdcard.c

.PHONY: test
test:
	@set -eu; work=$$(mktemp -d); trap 'rm -rf -- "$$work"' EXIT; \
	  mkdir "$$work/generated"; touch "$$work/generated/autoconf.h"; \
	  $(CC) $(SD_TEST_FLAGS) -DCONFIG_SDCARD_IMG_PATH='"default.img"' \
	    $(SD_TEST_SRCS) -o "$$work/test_sdcard"; \
	  $(CC) $(SD_TEST_FLAGS) -DCONFIG_SDCARD_IMG_PATH='"fixed.img"' -DCONFIG_SDCARD_WRITABLE=1 \
	    -DCONFIG_SDCARD_FIXED_SIZE=1 -DCONFIG_SDCARD_SIZE_MIB=32768 $(SD_TEST_SRCS) -o "$$work/fixed"; \
	  cd "$$work"; \
	  unset NEMU_SDCARD NEMU_SDCARD_MODE; ./test_sdcard default.img; \
	  NEMU_SDCARD=card.img NEMU_SDCARD_MODE=ro ./test_sdcard card.img; \
	  NEMU_SDCARD=rw.img NEMU_SDCARD_MODE=rw ./test_sdcard rw.img writable; \
	  NEMU_SDCARD=rw.img ./test_sdcard persisted; \
	  NEMU_SDCARD_MODE=RW ./test_sdcard; \
	  NEMU_SDCARD_MODE= ./test_sdcard; \
	  NEMU_SDCARD_MODE=rw ./test_sdcard reader-lock; \
	  NEMU_SDCARD_MODE=ro ./test_sdcard writer-lock; \
	  NEMU_SDCARD= ./test_sdcard; \
	  NEMU_SDCARD=missing.img ./test_sdcard; \
	  NEMU_SDCARD=. ./test_sdcard; \
	  : > empty.img; NEMU_SDCARD=empty.img ./test_sdcard; \
	  truncate -s 513 partial.img; NEMU_SDCARD=partial.img ./test_sdcard; \
	  ./fixed fixed.img writable; \
	  ./fixed; test "$$(stat -c %s fixed.img)" = 512; \
	  truncate -s 32G fixed.img; \
	  NEMU_SDCARD_MODE=ro ./fixed protected; \
	  NEMU_SDCARD_MODE=invalid ./fixed; \
	  NEMU_SDCARD='' ./fixed; \
	  NEMU_SDCARD=rw.img NEMU_SDCARD_MODE=ro ./fixed; \
	  echo "SD card tests passed"
