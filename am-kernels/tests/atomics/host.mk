# Host state replacement has no guest instruction. Link the actual NEMU
# objects, substituting a small test entry point for the interactive monitor.
atomic_host_source := $(dir $(lastword $(MAKEFILE_LIST)))host.c
atomic_host_objects := $(filter-out %/nemu-main.o %/cpu/difftest/ref.o,$(OBJS))

.PHONY: atomic-host
atomic-host: $(atomic_host_objects) $(ARCHIVES)
	$(CC) $(CFLAGS) -c $(atomic_host_source) -o $(BUILD_DIR)/atomic-host.o
	$(CC) $(CFLAGS) -c src/cpu/difftest/ref.c -o $(BUILD_DIR)/atomic-ref.o
	$(LD) -o $(BUILD_DIR)/atomic-host $(BUILD_DIR)/atomic-host.o $(BUILD_DIR)/atomic-ref.o $(atomic_host_objects) $(LDFLAGS) $(ARCHIVES) $(LIBS)
