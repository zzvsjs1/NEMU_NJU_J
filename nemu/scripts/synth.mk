# The ROMs are opened on demand. Only the explicitly prepared source files
# determine whether the host can build the backend, including on offline builds.
SC55_DOOM := $(abspath $(NEMU_HOME)/../navy-apps/apps/doom)
SC55_SETUP_INPUTS := $(addprefix $(SC55_DOOM)/sc55/,upstream/src/backend/mcu.cpp generated/mcu.cpp generated/unscramble.cpp generated/roms.inc)
SC55_PREPARED := $(if $(filter-out $(wildcard $(SC55_SETUP_INPUTS)),$(SC55_SETUP_INPUTS)),0,1)
SC55_OUT := $(OBJ_DIR)/sc55
SCEMU_DIR := $(NEMU_HOME)/tools/scemu
SCEMU_SRC := $(SCEMU_DIR)/upstream
SCEMU_PREPARED := $(if $(wildcard $(SCEMU_SRC)/.revision),1,0)
SYNTH_STAMP := $(OBJ_DIR)/synth/prepared-$(SC55_PREPARED)-$(SCEMU_PREPARED)

# Changing backend availability must also rebuild the MMIO controller when
# switching back to a configuration that has already been built.
$(SYNTH_STAMP):
	@mkdir -p $(@D)
	@rm -f $(@D)/prepared-*
	@touch $@

$(OBJ_DIR)/src/device/synth.o: private CFLAGS += -DNEMU_SC55_PREPARED=$(SC55_PREPARED) -DNEMU_SCEMU_PREPARED=$(SCEMU_PREPARED)
$(OBJ_DIR)/src/device/synth.o: $(SYNTH_STAMP)

ifeq ($(SC55_PREPARED),1)
ARCHIVES += $(SC55_OUT)/libsc55.a

# Let the core's own makefile track its generated sources and includes.
.PHONY: sc55-check
$(SC55_OUT)/libsc55.a: sc55-check
	@$(MAKE) -s -C "$(SC55_DOOM)" -f sc55/host.mk OUT="$(SC55_OUT)" CC="$(CC)" CXX="$(CXX)" "$@"
endif

ifeq ($(SCEMU_PREPARED),1)
SCEMU_OUT := $(OBJ_DIR)/scemu/build
SCEMU_PROJECT := $(OBJ_DIR)/scemu/source
SCEMU_LIBS := $(addprefix $(SCEMU_OUT)/,libscemu.a libscemu_core.a libsljit.a)
ARCHIVES += $(SCEMU_LIBS)
LIBS += -lz
CXXSRC += src/device/scemu.cc
SCEMU_OBJ := $(OBJ_DIR)/src/device/scemu.o
$(SCEMU_OBJ): private CXXFLAGS += -std=c++20 -I$(SCEMU_SRC)/src -DNEMU_SCEMU_DEFAULT_DIR='"$(SCEMU_DIR)/roms"'
$(SCEMU_OBJ): $(SCEMU_SRC)/.revision

# The upstream build starts the editor with QuickJS even with tools and
# plugins off. Keep the core targets in a separate CMake project so that
# updating the Git checkout never has to overwrite local build changes.
$(SCEMU_OUT)/Makefile: $(SCEMU_SRC)/.revision $(SCEMU_SRC)/CMakeLists.txt $(NEMU_HOME)/scripts/synth.mk
	@mkdir -p "$(SCEMU_PROJECT)"
	@ln -sfn "$(SCEMU_SRC)/src" "$(SCEMU_PROJECT)/src"
	@ln -sfn "$(SCEMU_SRC)/thirdparty" "$(SCEMU_PROJECT)/thirdparty"
	@sed '/^add_subdirectory(thirdparty\/quickjs[ )]/,$$d' "$(SCEMU_SRC)/CMakeLists.txt" > "$(SCEMU_PROJECT)/CMakeLists.txt"
	@cmake -S "$(SCEMU_PROJECT)" -B "$(SCEMU_OUT)" -G "Unix Makefiles" -DCMAKE_BUILD_TYPE=Release \
	    -DCMAKE_C_COMPILER="$(CC)" -DCMAKE_CXX_COMPILER="$(CXX)" -DSCEMU_BUILD_PLUGIN=OFF -DSCEMU_BUILD_TOOLS=OFF \
	    -DCMAKE_DISABLE_FIND_PACKAGE_OpenGL=ON -DCMAKE_DISABLE_FIND_PACKAGE_X11=ON

# Ask CMake once for the three archives even in a parallel build.
.PHONY: scemu-libs check-scemu
scemu-libs: $(SCEMU_OUT)/Makefile
	+@cmake --build "$(SCEMU_OUT)" --target scemu
$(SCEMU_LIBS): scemu-libs

check-scemu: $(SCEMU_OBJ) $(SCEMU_LIBS)
	@$(CXX) -std=c++20 $(CFLAGS_BUILD) -UNDEBUG tools/scemu/test.cc $^ -lz -o $(SCEMU_OUT)/test
	@$(SCEMU_OUT)/test
else
.PHONY: check-scemu
check-scemu:
	@echo "Run scripts/setup-scemu.sh with the SC-88Pro and SD-90 ROMs first." >&2
	@exit 1
endif
