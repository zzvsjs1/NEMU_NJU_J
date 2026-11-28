# Build the same headless engine and generated chip sources for native NEMU.
# Invoked with the Doom application as the working directory.
include sc55/rules.mk

HOST_OBJS := $(addprefix $(OUT)/,$(addsuffix .o,$(basename $(SRCS))))
HOST_FLAGS := -O3 -g -fPIC -MMD -MP

$(OUT)/libsc55.a: $(HOST_OBJS)
	$(AR) rcs $@ $^

$(OUT)/sc55/navy_engine.o: $(SC55_ENGINE_INPUTS) $(SC55_H8_INPUTS)
$(OUT)/sc55/navy_engine.o: private ROM_FLAG := -DNEMU_SC55_HOST_ROM_DIR='"$(CURDIR)/game/sc55"'

$(OUT)/%.o: %.cpp sc55/host.mk
	@mkdir -p $(@D)
	$(CXX) -std=c++23 $(HOST_FLAGS) $(ROM_FLAG) -iquote sc55 -iquote $(SC55_BACKEND) -c $< -o $@

$(OUT)/%.o: %.c sc55/host.mk
	@mkdir -p $(@D)
	$(CC) $(HOST_FLAGS) -c $< -o $@

-include $(HOST_OBJS:.o=.d)
