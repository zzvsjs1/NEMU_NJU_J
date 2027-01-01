# Makefile for AbstractMachine Kernels and Libraries

### *Get a more readable version of this Makefile* by `make html` (requires python-markdown)
html:
	cat Makefile | sed 's/^\([^#]\)/    \1/g' | markdown_py > Makefile.html
.PHONY: html

## 1. Basic Setup and Checks

### Default to create a bare-metal kernel image
ifeq ($(MAKECMDGOALS),)
  MAKECMDGOALS  = image
  .DEFAULT_GOAL = image
endif

### Override checks when `make clean/clean-all/html`
ifeq ($(findstring $(MAKECMDGOALS),clean|clean-all|html),)

### Print build info message
$(info # Building $(NAME)-$(MAKECMDGOALS) [$(ARCH)])

### Check: environment variable `$AM_HOME` looks sane
ifeq ($(wildcard $(AM_HOME)/am/include/am.h),)
  $(error $$AM_HOME must be an AbstractMachine repo)
endif

### Check: environment variable `$ARCH` must be in the supported list
ARCHS = $(basename $(notdir $(shell ls $(AM_HOME)/scripts/*.mk)))
ifeq ($(filter $(ARCHS), $(ARCH)), )
  $(error Expected $$ARCH in {$(ARCHS)}, Got "$(ARCH)")
endif

### Extract instruction set architecture (`ISA`) and platform from `$ARCH`. Example: `ARCH=x86_64-qemu -> ISA=x86_64; PLATFORM=qemu`
ARCH_SPLIT = $(subst -, ,$(ARCH))
ISA        = $(word 1,$(ARCH_SPLIT))
PLATFORM   = $(word 2,$(ARCH_SPLIT))

### Check if there is something to build
ifeq ($(flavor SRCS), undefined)
  $(error Nothing to build)
endif

### Checks end here
endif

## 2. General Compilation Targets

### Create the destination directory (`build/$ARCH`)
WORK_DIR  = $(shell pwd)
DST_DIR   = $(WORK_DIR)/build/$(ARCH)
$(shell mkdir -p $(DST_DIR))

### Compilation targets (a binary image or archive)
IMAGE_REL = build/$(NAME)-$(ARCH)
IMAGE     = $(abspath $(IMAGE_REL))
ARCHIVE   = $(WORK_DIR)/build/$(NAME)-$(ARCH).a

### Ramdisk generator
ifneq ($(MAKECMDGOALS),archive)
ifdef diskfilelist
RAMDISK_SRC = $(WORK_DIR)/build/$(NAME).ramdisk.c
$(RAMDISK_SRC): $(diskfilelist)
	python $(AM_HOME)/tools/gen-ramdisk.py $@ $^

SRCS += $(RAMDISK_SRC)
endif
endif

### Collect the files to be linked: object files (`.o`) and libraries (`.a`)
OBJS      = $(addprefix $(DST_DIR)/, $(addsuffix .o, $(basename $(SRCS))))
LIBS     := $(sort $(LIBS) am klib) # lazy evaluation ("=") causes infinite recursions
LINKAGE  += $(OBJS)  # library archives are added by LIB_TEMPLATE below

## 3. General Compilation Flags

### (Cross) compilers, e.g., mips-linux-gnu-g++
AS        = $(CROSS_COMPILE)gcc
CC        = $(CROSS_COMPILE)gcc
CXX       = $(CROSS_COMPILE)g++
LD        = $(CROSS_COMPILE)ld
AR        = $(CROSS_COMPILE)ar
OBJDUMP   = $(CROSS_COMPILE)objdump
OBJCOPY   = $(CROSS_COMPILE)objcopy
READELF   = $(CROSS_COMPILE)readelf

### Compilation flags
INC_PATH += $(WORK_DIR)/include $(addsuffix /include/, $(addprefix $(AM_HOME)/, $(LIBS)))
INCFLAGS += $(addprefix -I, $(INC_PATH))

ARCH_H := arch/$(ARCH).h
CFLAGS   += -O2 -MMD -Wall -Werror $(INCFLAGS) \
            -D__ISA__=\"$(ISA)\" -D__ISA_$(shell echo $(ISA) | tr a-z A-Z)__ \
            -D__ARCH__=$(ARCH) -D__ARCH_$(shell echo $(ARCH) | tr a-z A-Z | tr - _) \
            -D__PLATFORM__=$(PLATFORM) -D__PLATFORM_$(shell echo $(PLATFORM) | tr a-z A-Z | tr - _) \
            -DARCH_H=\"$(ARCH_H)\" \
            -fno-asynchronous-unwind-tables -fno-builtin -fno-stack-protector \
            -Wno-main -U_FORTIFY_SOURCE -fvisibility=hidden
CXXFLAGS += $(CFLAGS) -ffreestanding
ifneq ($(filter riscv32-nemu riscv32e-nemu riscv64-nemu,$(ARCH)),)
# Propagate the application profile to C libraries as well. Their frames
# may be crossed when a callback throws. C-only kernels keep their old ABI.
AM_CXX_RUNTIME ?= $(if $(filter %.cc %.cpp,$(SRCS)),1,0)
export AM_CXX_RUNTIME
ifeq ($(AM_CXX_RUNTIME),1)
CFLAGS   += -funwind-tables -mno-relax
CXXFLAGS += -frtti -fexceptions
# The installed freestanding <cstdlib> cannot detect klib's exit functions.
CXXFLAGS += -D_GLIBCXX_HAVE_AT_QUICK_EXIT=1 -D_GLIBCXX_HAVE_QUICK_EXIT=1
endif
else
CXXFLAGS += -fno-rtti -fno-exceptions
endif
ASFLAGS  += -MMD $(INCFLAGS)
LDFLAGS  += -z noexecstack $(addprefix -T, $(LDSCRIPTS))

COMPILE_COMMANDS_SCRIPT ?= $(abspath $(AM_HOME)/../scripts/update_compile_commands.py)
ifeq ($(COMPILE_COMMANDS),1)
record_compile_command = @python3 "$(COMPILE_COMMANDS_SCRIPT)" add --directory "$(WORK_DIR)" --file "$(realpath $(1))" --output "$(abspath $(2))" -- $(3)
else
record_compile_command = @:
endif

## 4. Arch-Specific Configurations

### Paste in arch-specific configurations (e.g., from `scripts/x86_64-qemu.mk`)
-include $(AM_HOME)/scripts/$(ARCH).mk

include $(dir $(realpath $(AM_HOME)/Makefile))../scripts/guest-build-config.mk

## 5. Compilation Rules

### Rule (compile): a single `.c` -> `.o` (gcc)
$(DST_DIR)/%.o: %.c
	@mkdir -p $(dir $@) && echo + CC $<
	@$(CC) -std=$(C_STANDARD) $(CFLAGS) -c -o $@ $(realpath $<)
	$(call record_compile_command,$<,$@,$(CC) -std=$(C_STANDARD) $(CFLAGS) -c -o $(abspath $@) $(realpath $<))

### Rule (compile): a single `.cc` -> `.o` (g++)
$(DST_DIR)/%.o: %.cc
	@mkdir -p $(dir $@) && echo + CXX $<
	@$(CXX) -std=$(CXX_STANDARD) $(CXXFLAGS) -c -o $@ $(realpath $<)
	$(call record_compile_command,$<,$@,$(CXX) -std=$(CXX_STANDARD) $(CXXFLAGS) -c -o $(abspath $@) $(realpath $<))

### Rule (compile): a single `.cpp` -> `.o` (g++)
$(DST_DIR)/%.o: %.cpp
	@mkdir -p $(dir $@) && echo + CXX $<
	@$(CXX) -std=$(CXX_STANDARD) $(CXXFLAGS) -c -o $@ $(realpath $<)
	$(call record_compile_command,$<,$@,$(CXX) -std=$(CXX_STANDARD) $(CXXFLAGS) -c -o $(abspath $@) $(realpath $<))

### Rule (compile): a single `.S` -> `.o` (gcc, which preprocesses and calls as)
$(DST_DIR)/%.o: %.S
	@mkdir -p $(dir $@) && echo + AS $<
	@$(AS) $(ASFLAGS) -c -o $@ $(realpath $<)
	$(call record_compile_command,$<,$@,$(AS) $(ASFLAGS) -c -o $(abspath $@) $(realpath $<))

ifeq ($(MAKECMDGOALS),archive)
### Rule (archive): objects (`*.o`) -> `ARCHIVE.a` (ar)
# Recreate the archive when the configuration changes so removed sources do
# not leave obsolete members behind for the next kernel link.
$(ARCHIVE): $(OBJS)
	@echo + AR "->" $(shell realpath $@ --relative-to .)
	@rm -f $@
	@$(AR) rcs $@ $^
else
# $(1): library name
define LIB_TEMPLATE =
$$(AM_HOME)/$(1)/build/$(1)-$$(ARCH).a: force
	@$$(MAKE) -s -C $$(AM_HOME)/$(1) archive
LINKAGE += $$(AM_HOME)/$(1)/build/$(1)-$$(ARCH).a
endef

### Rule (recursive make): build a dependent library (am, klib, ...)
$(foreach lib, $(LIBS), $(eval $(call LIB_TEMPLATE,$(lib))))

# RV32 needs arithmetic helpers even in C. C++ also needs the matching
# static DWARF unwinder on RV64. Installed multilibs can use a different ABI.
AM_GCC_ARCHS := riscv32-nemu riscv32e-nemu riscv32e-npc
ifeq ($(AM_CXX_RUNTIME),1)
AM_GCC_ARCHS += riscv64-nemu
endif
ifneq ($(filter $(ARCH),$(AM_GCC_ARCHS)),)
AM_RUNTIME_DIR ?= $(dir $(realpath $(AM_HOME)/Makefile))../navy-apps/scripts/runtime
AM_PROFILE := $(ARCH)$(if $(filter 1,$(AM_CXX_RUNTIME)),-cxx)
AM_LIBDIR := $(AM_RUNTIME_DIR)/../../runtime/build/bare-$(AM_PROFILE)
AM_RUNTIME_LIBS := $(AM_LIBDIR)/libgcc.a
ifeq ($(AM_CXX_RUNTIME),1)
AM_CRT_BEGIN := $(AM_LIBDIR)/crtbegin.o
AM_CRT_END := $(AM_LIBDIR)/crtend.o
AM_RUNTIME_LIBS := $(AM_LIBDIR)/libsupc++.a $(AM_RUNTIME_LIBS)
endif
$(AM_RUNTIME_LIBS) $(AM_CRT_BEGIN) $(AM_CRT_END) &: force
	@CROSS_COMPILE="$(CROSS_COMPILE)" bash "$(AM_RUNTIME_DIR)/bare.sh" "$(AM_PROFILE)"
LINKAGE += $(AM_RUNTIME_LIBS)
else ifneq ($(filter x86 mips32 loongarch32r,$(ISA)),)
LINKAGE += $(shell $(CC) $(CFLAGS) -print-libgcc-file-name)
endif
endif

### Rule (link): objects (`*.o`) and libraries (`*.a`) -> `IMAGE.elf`, the final ELF binary to be packed into image (ld)
$(IMAGE).elf: $(LINKAGE) $(LDSCRIPTS) $(AM_CRT_BEGIN) $(AM_CRT_END)
	@echo \# Creating image [$(ARCH)]
	@echo + LD "->" $(IMAGE_REL).elf
ifneq ($(filter $(ARCH),native),)
	@$(CXX) -o $@ -Wl,--whole-archive $(LINKAGE) -Wl,-no-whole-archive $(LDFLAGS_CXX)
else
	@$(LD) $(LDFLAGS) -o $@ $(AM_CRT_BEGIN) --start-group $(LINKAGE) --end-group $(AM_CRT_END)
endif

### Rule (`#include` dependencies): paste in `.d` files generated by gcc on `-MMD`
-include $(addprefix $(DST_DIR)/, $(addsuffix .d, $(basename $(SRCS))))

## 6. Miscellaneous

### Build order control
image: image-dep
archive: $(ARCHIVE)
image-dep: $(IMAGE).elf
.PHONY: image image-dep archive run

### Force to rebuild a rule
force:
.PHONY: force

### Clean a single project (remove `build/`)
clean:
	rm -rf Makefile.html $(WORK_DIR)/build/
.PHONY: clean

### Clean all sub-projects within depth 2 (and ignore errors)
CLEAN_ALL = $(dir $(shell find . -mindepth 2 -name Makefile))
clean-all: $(CLEAN_ALL) clean
$(CLEAN_ALL):
	-@$(MAKE) -s -C $@ clean
.PHONY: clean-all $(CLEAN_ALL)
