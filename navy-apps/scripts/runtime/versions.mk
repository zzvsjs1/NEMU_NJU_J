# Shared by GNU make and Bash. Keep assignments valid in both.
NAVY_VERSION=16.1.0
NAVY_TARGET=riscv64-unknown-elf
NAVY_GCC_SHA256=50efb4d94c3397aff3b0d61a5abd748b4dd31d9d3f2ab7be05b171d36a510f79
NAVY_NEWLIB_REVISION=0398290951f78b5069a04276a7b0536c3b21407d

# Each ABI has its own sysroot and build lock. Preserve the original RV64 path.
NAVY_CXX_DIR_riscv32=riscv32
NAVY_CXX_DIR_riscv32e=riscv32e
NAVY_CXX_DIR_riscv64=pthread
