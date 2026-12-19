CC := clang
LD := ld.lld
AS := nasm

BUILD_DIR := build
KERNEL_ELF := $(BUILD_DIR)/kernel.elf
LINKER_SCRIPT := arch/x86_64/linker.ld

KERNEL_OPT ?= -O2
KERNEL_CFLAGS := -std=c11 $(KERNEL_OPT) -ffreestanding -nostdlib -fno-builtin -fno-strict-aliasing \
    -Wall -Wextra -Werror -mno-red-zone -mno-mmx -mno-sse -mno-sse2 -mcmodel=kernel \
    -fno-omit-frame-pointer -fno-stack-protector -fsanitize=undefined \
    -Ikernel/include -Iarch/x86_64/include
KERNEL_ASFLAGS := -f elf64
KERNEL_LDFLAGS := -T $(LINKER_SCRIPT) -nostdlib -z max-page-size=0x1000

KERNEL_C_SRCS := \
    kernel/src/boot_info.c \
    kernel/src/klib.c \
    kernel/src/ubsan.c \
    kernel/src/kmain.c
KERNEL_ASM_SRCS := arch/x86_64/entry.asm

KERNEL_OBJS := \
    $(patsubst %.c,$(BUILD_DIR)/%.o,$(KERNEL_C_SRCS)) \
    $(patsubst %.asm,$(BUILD_DIR)/%.o,$(KERNEL_ASM_SRCS))

HOST_CFLAGS := -std=c11 -Wall -Wextra -Werror -g -O1 -Ikernel/include
HOST_SAN_FLAGS := -fsanitize=address,undefined -fno-omit-frame-pointer
PERF_CFLAGS := -std=c11 -O2 -Wall -Wextra -Werror -fno-builtin -fno-strict-aliasing \
    -mno-mmx -mno-sse -mno-sse2 -Ikernel/include
PERF_HARNESS_CFLAGS := -std=c11 -O2 -Wall -Wextra -Werror -fno-builtin -Ikernel/include

.PHONY: all kernel test-host perf-build perf qemu clean

all: kernel

kernel: $(KERNEL_ELF)

$(BUILD_DIR)/%.o: %.c
	@mkdir -p $(dir $@)
	$(CC) $(KERNEL_CFLAGS) -c $< -o $@

$(BUILD_DIR)/%.o: %.asm
	@mkdir -p $(dir $@)
	$(AS) $(KERNEL_ASFLAGS) $< -o $@

$(KERNEL_ELF): $(KERNEL_OBJS) $(LINKER_SCRIPT)
	@mkdir -p $(BUILD_DIR)
	$(LD) $(KERNEL_LDFLAGS) $(KERNEL_OBJS) -o $@

test-host:
	@mkdir -p $(BUILD_DIR)/tests
	$(CC) $(HOST_CFLAGS) $(HOST_SAN_FLAGS) \
	    tests/test_memory_map.c -o $(BUILD_DIR)/tests/test_memory_map
	$(CC) $(HOST_CFLAGS) $(HOST_SAN_FLAGS) \
	    tests/test_boot_info.c kernel/src/boot_info.c -o $(BUILD_DIR)/tests/test_boot_info
	$(CC) $(HOST_CFLAGS) -fno-builtin -Wno-memset-transposed-args \
	    -fsanitize=undefined -fno-omit-frame-pointer \
	    tests/test_klib.c kernel/src/klib.c -o $(BUILD_DIR)/tests/test_klib
	$(CC) $(HOST_CFLAGS) -fno-builtin -Wno-memset-transposed-args \
	    -fsanitize=undefined -fno-omit-frame-pointer \
	    tests/test_klib_alignment.c kernel/src/klib.c -o $(BUILD_DIR)/tests/test_klib_alignment
	$(CC) $(HOST_CFLAGS) -fno-omit-frame-pointer \
	    tests/test_ubsan.c kernel/src/ubsan.c -o $(BUILD_DIR)/tests/test_ubsan
	./$(BUILD_DIR)/tests/test_memory_map
	./$(BUILD_DIR)/tests/test_boot_info
	./$(BUILD_DIR)/tests/test_klib
	./$(BUILD_DIR)/tests/test_klib_alignment
	./$(BUILD_DIR)/tests/test_ubsan
	./tests/test_arch_isolation.sh

perf-build:
	@mkdir -p $(BUILD_DIR)/perf
	$(CC) $(PERF_CFLAGS) -c kernel/src/klib.c -o $(BUILD_DIR)/perf/klib.o
	$(CC) $(PERF_CFLAGS) -c kernel/src/boot_info.c -o $(BUILD_DIR)/perf/boot_info.o
	$(CC) $(PERF_HARNESS_CFLAGS) -c perf/bench_klib.c -o $(BUILD_DIR)/perf/bench_klib.o
	$(CC) $(PERF_HARNESS_CFLAGS) -fno-builtin \
	    $(BUILD_DIR)/perf/bench_klib.o $(BUILD_DIR)/perf/klib.o $(BUILD_DIR)/perf/boot_info.o \
	    -o $(BUILD_DIR)/perf/bench_klib

perf: perf-build
	./scripts/run-perf.sh

qemu: kernel
	./scripts/run-qemu-test.sh

clean:
	rm -rf $(BUILD_DIR)
