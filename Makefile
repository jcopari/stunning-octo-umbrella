CC := clang
LD := ld.lld
AS := nasm
PE_LINK := lld-link

BUILD_DIR := build
KERNEL_ELF := $(BUILD_DIR)/kernel.elf
KERNEL_TEST_ELF := $(BUILD_DIR)/kernel-test.elf
BOOT_EFI := $(BUILD_DIR)/BOOTX64.EFI
INITRD_TAR := $(BUILD_DIR)/initrd.tar
ESP_IMG := $(BUILD_DIR)/esp.img
ESP_TEST_IMG := $(BUILD_DIR)/esp-test.img
LINKER_SCRIPT := arch/x86_64/linker.ld

KERNEL_OPT ?= -O2
KERNEL_CFLAGS := -std=c11 $(KERNEL_OPT) -ffreestanding -nostdlib -fno-builtin -fno-strict-aliasing \
    -Wall -Wextra -Werror -mno-red-zone -mno-mmx -mno-sse -mno-sse2 -mcmodel=kernel \
    -fno-omit-frame-pointer -fno-stack-protector -fsanitize=undefined -MMD -MP \
    -Ikernel/include -Iarch/x86_64/include
KERNEL_TEST_CFLAGS := $(KERNEL_CFLAGS) -DKERNEL_TEST_EXIT
KERNEL_ASFLAGS := -f elf64
KERNEL_LDFLAGS := -T $(LINKER_SCRIPT) -nostdlib -z max-page-size=0x1000

KERNEL_C_SRCS := \
    kernel/src/boot_info.c \
    kernel/src/klib.c \
    kernel/src/kformat.c \
    kernel/src/kprintf.c \
    kernel/src/kpanic.c \
    kernel/src/desc_tables.c \
    kernel/src/acpi_madt.c \
    kernel/src/cpu_local.c \
    kernel/src/spinlock.c \
    kernel/src/pmm_buddy.c \
    kernel/src/vmm.c \
    kernel/src/slab.c \
    kernel/src/kstack.c \
    kernel/src/thread.c \
    kernel/src/sched.c \
    kernel/src/smp_stress.c \
    kernel/src/ubsan.c \
    kernel/src/kmain.c \
    arch/x86_64/serial.c \
    arch/x86_64/gdt.c \
    arch/x86_64/idt.c \
    arch/x86_64/early_mmu.c \
    arch/x86_64/pic8259.c \
    arch/x86_64/lapic.c \
    arch/x86_64/apic_timer.c \
    arch/x86_64/pat.c \
    arch/x86_64/fpu.c \
    arch/x86_64/tlb_shootdown.c \
    arch/x86_64/smp_info.c \
    arch/x86_64/smp_boot.c \
    arch/x86_64/mem_init.c \
    arch/x86_64/mem_selftest.c \
    arch/x86_64/sched_arch.c \
    arch/x86_64/boot_check.c
KERNEL_ASM_SRCS := \
    arch/x86_64/entry.asm \
    arch/x86_64/isr.asm \
    arch/x86_64/ap_trampoline.asm \
    arch/x86_64/context_switch.asm

KERNEL_OBJS := \
    $(patsubst %.c,$(BUILD_DIR)/%.o,$(KERNEL_C_SRCS)) \
    $(patsubst %.asm,$(BUILD_DIR)/%.o,$(KERNEL_ASM_SRCS))

KERNEL_TEST_OBJS := \
    $(patsubst %.c,$(BUILD_DIR)/test-objs/%.o,$(KERNEL_C_SRCS)) \
    $(patsubst %.asm,$(BUILD_DIR)/test-objs/%.o,$(KERNEL_ASM_SRCS))

BOOT_CFLAGS := --target=x86_64-unknown-windows -std=c11 -O2 -ffreestanding -fno-builtin \
    -fno-strict-aliasing -fno-stack-protector -mno-red-zone -mno-stack-arg-probe \
    -Wall -Wextra -Werror -MMD -MP -Iboot/include -Ikernel/include
BOOT_C_SRCS := \
    boot/src/elf_loader.c \
    boot/src/mmap_norm.c \
    boot/src/paging_builder.c \
    boot/src/efi_fs.c \
    boot/src/efi_gop.c \
    boot/src/efi_pe.c \
    boot/src/efi_mem.c \
    boot/src/efi_main.c
BOOT_OBJS := \
    $(patsubst boot/src/%.c,$(BUILD_DIR)/boot/%.obj,$(BOOT_C_SRCS)) \
    $(BUILD_DIR)/boot/klib.obj \
    $(BUILD_DIR)/boot/handover.obj

HOST_CFLAGS := -std=c11 -Wall -Wextra -Werror -g -O1 -Ikernel/include
HOST_BOOT_CFLAGS := $(HOST_CFLAGS) -fno-strict-aliasing -Iboot/include
HOST_SAN_FLAGS := -fsanitize=address,undefined -fno-omit-frame-pointer
PERF_CFLAGS := -std=c11 -O2 -Wall -Wextra -Werror -fno-builtin -fno-strict-aliasing \
    -mno-mmx -mno-sse -mno-sse2 -Ikernel/include
PERF_HARNESS_CFLAGS := -std=c11 -O2 -Wall -Wextra -Werror -fno-builtin -Ikernel/include
FUZZ_SECONDS ?= 5
FUZZ_CFLAGS := -std=c11 -O1 -g -Wall -Wextra -Werror -fno-strict-aliasing \
    -fsanitize=fuzzer,address,undefined -Ikernel/include -Iboot/include

.PHONY: all kernel kernel-test boot esp esp-test test-host fuzz perf-build perf qemu clean

all: kernel boot esp

kernel: $(KERNEL_ELF)

kernel-test: $(KERNEL_TEST_ELF)

boot: $(BOOT_EFI)

esp: $(ESP_IMG)

esp-test: $(ESP_TEST_IMG)

$(BUILD_DIR)/%.o: %.c
	@mkdir -p $(dir $@)
	$(CC) $(KERNEL_CFLAGS) -c $< -o $@

$(BUILD_DIR)/%.o: %.asm
	@mkdir -p $(dir $@)
	$(AS) $(KERNEL_ASFLAGS) $< -o $@

$(KERNEL_ELF): $(KERNEL_OBJS) $(LINKER_SCRIPT)
	@mkdir -p $(BUILD_DIR)
	$(LD) $(KERNEL_LDFLAGS) $(KERNEL_OBJS) -o $@

$(BUILD_DIR)/test-objs/%.o: %.c
	@mkdir -p $(dir $@)
	$(CC) $(KERNEL_TEST_CFLAGS) -c $< -o $@

$(BUILD_DIR)/test-objs/%.o: %.asm
	@mkdir -p $(dir $@)
	$(AS) $(KERNEL_ASFLAGS) -DKERNEL_TEST_EXIT $< -o $@

$(KERNEL_TEST_ELF): $(KERNEL_TEST_OBJS) $(LINKER_SCRIPT)
	@mkdir -p $(BUILD_DIR)
	$(LD) $(KERNEL_LDFLAGS) $(KERNEL_TEST_OBJS) -o $@

$(BUILD_DIR)/boot/%.obj: boot/src/%.c
	@mkdir -p $(dir $@)
	$(CC) $(BOOT_CFLAGS) -c $< -o $@

$(BUILD_DIR)/boot/klib.obj: kernel/src/klib.c
	@mkdir -p $(dir $@)
	$(CC) $(BOOT_CFLAGS) -c $< -o $@

$(BUILD_DIR)/boot/handover.obj: boot/src/handover.asm
	@mkdir -p $(dir $@)
	$(AS) -f win64 $< -o $@

$(BOOT_EFI): $(BOOT_OBJS)
	@mkdir -p $(BUILD_DIR)
	$(PE_LINK) /subsystem:efi_application /entry:efi_main /nodefaultlib /out:$@ $(BOOT_OBJS)

$(INITRD_TAR):
	@mkdir -p $(BUILD_DIR)
	rm -f $@
	truncate -s 1024 $@

$(ESP_IMG): $(BOOT_EFI) $(KERNEL_ELF) $(INITRD_TAR)
	@mkdir -p $(BUILD_DIR)
	rm -f $@
	truncate -s 64M $@
	mkfs.fat -F 32 $@ >/dev/null
	mmd -i $@ ::/EFI ::/EFI/BOOT
	mcopy -i $@ $(BOOT_EFI) ::/EFI/BOOT/BOOTX64.EFI
	mcopy -i $@ $(KERNEL_ELF) ::/kernel.elf
	mcopy -i $@ $(INITRD_TAR) ::/initrd.tar

$(ESP_TEST_IMG): $(BOOT_EFI) $(KERNEL_TEST_ELF) $(INITRD_TAR)
	@mkdir -p $(BUILD_DIR)
	rm -f $@
	truncate -s 64M $@
	mkfs.fat -F 32 $@ >/dev/null
	mmd -i $@ ::/EFI ::/EFI/BOOT
	mcopy -i $@ $(BOOT_EFI) ::/EFI/BOOT/BOOTX64.EFI
	mcopy -i $@ $(KERNEL_TEST_ELF) ::/kernel.elf
	mcopy -i $@ $(INITRD_TAR) ::/initrd.tar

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
	$(CC) $(HOST_BOOT_CFLAGS) $(HOST_SAN_FLAGS) \
	    tests/test_boot_elf.c boot/src/elf_loader.c -o $(BUILD_DIR)/tests/test_boot_elf
	$(CC) $(HOST_BOOT_CFLAGS) $(HOST_SAN_FLAGS) \
	    tests/test_boot_mmap.c boot/src/mmap_norm.c -o $(BUILD_DIR)/tests/test_boot_mmap
	$(CC) $(HOST_BOOT_CFLAGS) $(HOST_SAN_FLAGS) \
	    tests/test_boot_paging.c boot/src/paging_builder.c -o $(BUILD_DIR)/tests/test_boot_paging
	$(CC) $(HOST_BOOT_CFLAGS) $(HOST_SAN_FLAGS) \
	    tests/test_boot_integration.c boot/src/elf_loader.c boot/src/mmap_norm.c \
	    boot/src/paging_builder.c kernel/src/boot_info.c \
	    -o $(BUILD_DIR)/tests/test_boot_integration
	$(CC) $(HOST_CFLAGS) $(HOST_SAN_FLAGS) \
	    tests/test_kformat.c kernel/src/kformat.c -o $(BUILD_DIR)/tests/test_kformat
	$(CC) $(HOST_CFLAGS) $(HOST_SAN_FLAGS) \
	    tests/test_desc_tables.c kernel/src/desc_tables.c -o $(BUILD_DIR)/tests/test_desc_tables
	$(CC) $(HOST_CFLAGS) $(HOST_SAN_FLAGS) \
	    tests/test_kpanic_unwind.c kernel/src/kpanic.c kernel/src/kprintf.c kernel/src/kformat.c \
	    -o $(BUILD_DIR)/tests/test_kpanic_unwind
	$(CC) $(HOST_CFLAGS) $(HOST_SAN_FLAGS) \
	    tests/test_acpi_madt.c kernel/src/acpi_madt.c -o $(BUILD_DIR)/tests/test_acpi_madt
	$(CC) $(HOST_CFLAGS) $(HOST_SAN_FLAGS) \
	    tests/test_cpu_local.c kernel/src/cpu_local.c -o $(BUILD_DIR)/tests/test_cpu_local
	$(CC) $(HOST_CFLAGS) $(HOST_SAN_FLAGS) -pthread \
	    tests/test_spinlock.c kernel/src/spinlock.c -o $(BUILD_DIR)/tests/test_spinlock
	$(CC) $(HOST_CFLAGS) $(HOST_SAN_FLAGS) \
	    tests/test_pmm_buddy.c kernel/src/pmm_buddy.c kernel/src/spinlock.c \
	    -o $(BUILD_DIR)/tests/test_pmm_buddy
	$(CC) $(HOST_CFLAGS) $(HOST_SAN_FLAGS) \
	    tests/test_vmm.c kernel/src/vmm.c kernel/src/spinlock.c \
	    -o $(BUILD_DIR)/tests/test_vmm
	$(CC) $(HOST_CFLAGS) $(HOST_SAN_FLAGS) \
	    tests/test_slab.c kernel/src/slab.c kernel/src/spinlock.c \
	    -o $(BUILD_DIR)/tests/test_slab
	$(CC) $(HOST_CFLAGS) $(HOST_SAN_FLAGS) \
	    tests/test_kstack.c kernel/src/kstack.c kernel/src/vmm.c kernel/src/spinlock.c \
	    -o $(BUILD_DIR)/tests/test_kstack
	$(CC) $(HOST_CFLAGS) $(HOST_SAN_FLAGS) \
	    tests/test_thread.c kernel/src/thread.c -o $(BUILD_DIR)/tests/test_thread
	$(CC) $(HOST_CFLAGS) $(HOST_SAN_FLAGS) \
	    tests/test_sched.c kernel/src/sched.c kernel/src/thread.c kernel/src/spinlock.c \
	    -o $(BUILD_DIR)/tests/test_sched
	./$(BUILD_DIR)/tests/test_memory_map
	./$(BUILD_DIR)/tests/test_boot_info
	./$(BUILD_DIR)/tests/test_klib
	./$(BUILD_DIR)/tests/test_klib_alignment
	./$(BUILD_DIR)/tests/test_ubsan
	./$(BUILD_DIR)/tests/test_boot_elf
	./$(BUILD_DIR)/tests/test_boot_mmap
	./$(BUILD_DIR)/tests/test_boot_paging
	./$(BUILD_DIR)/tests/test_boot_integration
	./$(BUILD_DIR)/tests/test_kformat
	./$(BUILD_DIR)/tests/test_desc_tables
	./$(BUILD_DIR)/tests/test_kpanic_unwind
	./$(BUILD_DIR)/tests/test_acpi_madt
	./$(BUILD_DIR)/tests/test_cpu_local
	./$(BUILD_DIR)/tests/test_spinlock
	./$(BUILD_DIR)/tests/test_pmm_buddy
	./$(BUILD_DIR)/tests/test_vmm
	./$(BUILD_DIR)/tests/test_slab
	./$(BUILD_DIR)/tests/test_kstack
	./$(BUILD_DIR)/tests/test_thread
	./$(BUILD_DIR)/tests/test_sched
	./tests/test_arch_isolation.sh

fuzz:
	@mkdir -p $(BUILD_DIR)/fuzz
	$(CC) $(FUZZ_CFLAGS) tests/fuzz_boot_elf.c boot/src/elf_loader.c \
	    -o $(BUILD_DIR)/fuzz/fuzz_boot_elf
	$(CC) $(FUZZ_CFLAGS) tests/fuzz_boot_mmap.c boot/src/mmap_norm.c \
	    -o $(BUILD_DIR)/fuzz/fuzz_boot_mmap
	./$(BUILD_DIR)/fuzz/fuzz_boot_elf -max_total_time=$(FUZZ_SECONDS)
	./$(BUILD_DIR)/fuzz/fuzz_boot_mmap -max_total_time=$(FUZZ_SECONDS)

perf-build:
	@mkdir -p $(BUILD_DIR)/perf
	$(CC) $(PERF_CFLAGS) -c kernel/src/klib.c -o $(BUILD_DIR)/perf/klib.o
	$(CC) $(PERF_CFLAGS) -c kernel/src/boot_info.c -o $(BUILD_DIR)/perf/boot_info.o
	$(CC) $(PERF_HARNESS_CFLAGS) -c perf/bench_klib.c -o $(BUILD_DIR)/perf/bench_klib.o
	$(CC) $(PERF_HARNESS_CFLAGS) -fno-builtin \
	    $(BUILD_DIR)/perf/bench_klib.o $(BUILD_DIR)/perf/klib.o $(BUILD_DIR)/perf/boot_info.o \
	    -o $(BUILD_DIR)/perf/bench_klib
	$(CC) $(PERF_CFLAGS) -Iboot/include -c boot/src/elf_loader.c -o $(BUILD_DIR)/perf/elf_loader.o
	$(CC) $(PERF_CFLAGS) -Iboot/include -c boot/src/mmap_norm.c -o $(BUILD_DIR)/perf/mmap_norm.o
	$(CC) $(PERF_CFLAGS) -Iboot/include -c boot/src/paging_builder.c -o $(BUILD_DIR)/perf/paging_builder.o
	$(CC) $(PERF_HARNESS_CFLAGS) -Iboot/include -c perf/bench_boot.c -o $(BUILD_DIR)/perf/bench_boot.o
	$(CC) $(PERF_HARNESS_CFLAGS) -Iboot/include \
	    $(BUILD_DIR)/perf/bench_boot.o $(BUILD_DIR)/perf/elf_loader.o \
	    $(BUILD_DIR)/perf/mmap_norm.o $(BUILD_DIR)/perf/paging_builder.o \
	    -o $(BUILD_DIR)/perf/bench_boot
	$(CC) $(PERF_CFLAGS) -c kernel/src/kformat.c -o $(BUILD_DIR)/perf/kformat.o
	$(CC) $(PERF_CFLAGS) -c kernel/src/desc_tables.c -o $(BUILD_DIR)/perf/desc_tables.o
	$(CC) $(PERF_HARNESS_CFLAGS) -c perf/bench_etapa2a.c -o $(BUILD_DIR)/perf/bench_etapa2a.o
	$(CC) $(PERF_HARNESS_CFLAGS) \
	    $(BUILD_DIR)/perf/bench_etapa2a.o $(BUILD_DIR)/perf/kformat.o \
	    $(BUILD_DIR)/perf/desc_tables.o -o $(BUILD_DIR)/perf/bench_etapa2a
	$(CC) $(PERF_CFLAGS) -c kernel/src/acpi_madt.c -o $(BUILD_DIR)/perf/acpi_madt.o
	$(CC) $(PERF_HARNESS_CFLAGS) -c perf/bench_etapa2b.c -o $(BUILD_DIR)/perf/bench_etapa2b.o
	$(CC) $(PERF_HARNESS_CFLAGS) \
	    $(BUILD_DIR)/perf/bench_etapa2b.o $(BUILD_DIR)/perf/acpi_madt.o \
	    -o $(BUILD_DIR)/perf/bench_etapa2b
	$(CC) $(PERF_CFLAGS) -c kernel/src/spinlock.c -o $(BUILD_DIR)/perf/spinlock.o
	$(CC) $(PERF_CFLAGS) -c kernel/src/pmm_buddy.c -o $(BUILD_DIR)/perf/pmm_buddy.o
	$(CC) $(PERF_CFLAGS) -c kernel/src/vmm.c -o $(BUILD_DIR)/perf/vmm.o
	$(CC) $(PERF_CFLAGS) -c kernel/src/slab.c -o $(BUILD_DIR)/perf/slab.o
	$(CC) $(PERF_HARNESS_CFLAGS) -c perf/bench_etapa2c.c -o $(BUILD_DIR)/perf/bench_etapa2c.o
	$(CC) $(PERF_HARNESS_CFLAGS) \
	    $(BUILD_DIR)/perf/bench_etapa2c.o $(BUILD_DIR)/perf/spinlock.o \
	    $(BUILD_DIR)/perf/pmm_buddy.o $(BUILD_DIR)/perf/vmm.o \
	    $(BUILD_DIR)/perf/slab.o -o $(BUILD_DIR)/perf/bench_etapa2c
	$(CC) $(PERF_CFLAGS) -c kernel/src/thread.c -o $(BUILD_DIR)/perf/thread.o
	$(CC) $(PERF_CFLAGS) -c kernel/src/sched.c -o $(BUILD_DIR)/perf/sched.o
	$(CC) $(PERF_HARNESS_CFLAGS) -c perf/bench_etapa2d.c -o $(BUILD_DIR)/perf/bench_etapa2d.o
	$(CC) $(PERF_HARNESS_CFLAGS) \
	    $(BUILD_DIR)/perf/bench_etapa2d.o $(BUILD_DIR)/perf/sched.o \
	    $(BUILD_DIR)/perf/thread.o $(BUILD_DIR)/perf/spinlock.o \
	    -o $(BUILD_DIR)/perf/bench_etapa2d

perf: perf-build
	./scripts/run-perf.sh

qemu: esp-test
	./scripts/run-qemu-test.sh

clean:
	rm -rf $(BUILD_DIR)

KERNEL_DEPS := $(patsubst %.c,$(BUILD_DIR)/%.d,$(KERNEL_C_SRCS))
KERNEL_TEST_DEPS := $(patsubst %.c,$(BUILD_DIR)/test-objs/%.d,$(KERNEL_C_SRCS))
BOOT_DEPS := $(patsubst boot/src/%.c,$(BUILD_DIR)/boot/%.d,$(BOOT_C_SRCS)) $(BUILD_DIR)/boot/klib.d
-include $(KERNEL_DEPS) $(KERNEL_TEST_DEPS) $(BOOT_DEPS)
