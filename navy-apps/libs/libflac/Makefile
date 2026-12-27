# Build only the portable decoder. Navy targets do not share a host FPU,
# SIMD instruction set or libogg, and the audio path only opens native FLAC.
NAME = libflac
FLAC_VERSION = 1.5.0
FLAC_REVISION = 1507800de4b70e21be71f38caa0d9079d0bc6e45

ifneq ($(filter-out clean clean-all html init,$(or $(MAKECMDGOALS),archive)),)
ifeq ($(wildcard repo/src/libFLAC/stream_decoder.c),)
  $(shell bash $(NAVY_HOME)/../scripts/setup-libflac.sh $(FLAC_VERSION) $(FLAC_REVISION) >&2)
endif
ifneq ($(shell git -C repo rev-parse HEAD 2>/dev/null),$(FLAC_REVISION))
  $(error Expected Xiph FLAC $(FLAC_VERSION) at $(FLAC_REVISION) in $(CURDIR)/repo)
endif
endif

SRCS = $(addprefix repo/src/libFLAC/,bitmath.c bitreader.c cpu.c crc.c fixed.c float.c format.c lpc.c md5.c memory.c stream_decoder.c)

# RV32 newlib typedefs int32_t to long. Upstream's Rice reader mixes int *
# with FLAC__int32 * even though these are distinct types in that ABI.
# Use the exact residual type throughout the private reader, leaving the
# public headers and the pinned checkout unchanged.
ifneq ($(filter riscv32 riscv32e,$(ISA)),)
COMPAT := build/$(ISA)/reader
SRCS := $(filter-out %/bitreader.c %/stream_decoder.c,$(SRCS)) $(COMPAT)/bitreader.c $(COMPAT)/stream_decoder.c
INC_PATH += $(CURDIR)/$(COMPAT)/include $(CURDIR)/repo/src/libFLAC/include/private
endif

INC_PATH += $(CURDIR)/repo/include $(CURDIR)/repo/src/libFLAC/include
CFLAGS += -DNDEBUG -DFLAC__NO_ASM -DFLAC__INTEGER_ONLY_LIBRARY -DFLAC__HAS_OGG=0 -DFLAC__NO_DLL
CFLAGS += -DPACKAGE_VERSION=\"$(FLAC_VERSION)\" -DHAVE_INTTYPES_H -DHAVE_FSEEKO
CFLAGS += -DENABLE_64_BIT_WORDS=$(if $(filter native riscv64,$(ISA)),1,0)
include $(NAVY_HOME)/Makefile

ifdef COMPAT
# Explicit targets survive the build. Compiler dependency files refer to
# the generated .c files by absolute path on subsequent invocations.
READER_FILES := bitreader.c stream_decoder.c include/private/bitreader.h deduplication/bitreader_read_rice_signed_block.c
$(addprefix $(COMPAT)/,$(READER_FILES)): $(COMPAT)/%: repo/src/libFLAC/% Makefile
	@mkdir -p $(@D)
	@sed -e 's/int vals\[\]/FLAC__int32 vals[]/' -e 's/int \*val, \*end;/FLAC__int32 *val, *end;/' \
	     -e '/^FLAC__bool read_residual_partitioned_rice_(/,/^}/s/int i;/FLAC__int32 i;/' $< > $@

$(DST_DIR)/$(COMPAT)/bitreader.o $(DST_DIR)/$(COMPAT)/stream_decoder.o: $(COMPAT)/include/private/bitreader.h
$(DST_DIR)/$(COMPAT)/bitreader.o: $(COMPAT)/deduplication/bitreader_read_rice_signed_block.c
endif
