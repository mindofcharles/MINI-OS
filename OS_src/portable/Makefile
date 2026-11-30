# Invoke from the repository root; this build does not include the i386 Makefile.
.DEFAULT_GOAL := all
.DELETE_ON_ERROR:

SRC := OS_src/portable
OUT := build/portable
RULES := $(SRC)/Makefile

CLANG ?= clang
LLD ?= ld.lld
NASM ?= nasm
PYTHON ?= python3
LLVM_NM ?= llvm-nm
QEMU_X86 ?= qemu-system-x86_64
QEMU_ARM ?= qemu-system-aarch64

X86_DIR := $(OUT)/x86_64
ARM_DIR := $(OUT)/aarch64
X86_BASE := 0x00200000
X86_LIMIT := 0x00400000
ARM_BASE := 0x40200000
ARM_LIMIT := 0x40400000
X86_BOOT := $(X86_DIR)/boot-sector.bin
PC_SRC := $(SRC)/platform/pc
X86_DISK_BOOT := $(X86_DIR)/disk-bootstrap.bin
X86_DISK := $(X86_DIR)/kernel.img
X86_FAULT_DISK := $(X86_DIR)/fault.img
PC_DISK_LAYOUT := $(PC_SRC)/disk_layout.def
PC_DISK_PACKER := tools/mk_portable_pc_disk.py

KERNEL_FLAGS := -std=c17 -ffreestanding -fno-pic -fno-stack-protector -mgeneral-regs-only \
                -O2 -Wall -Wextra -Werror -pedantic-errors -I$(SRC)/include
X86_FLAGS := --target=x86_64-unknown-none-elf -mno-red-zone $(KERNEL_FLAGS)
ARM_FLAGS := --target=aarch64-unknown-none-elf $(KERNEL_FLAGS)
LINK_FLAGS := -T $(SRC)/kernel.ld --orphan-handling=error --no-undefined -z max-page-size=4096

CORE_SRCS := core/memory.c core/runtime.c
X86_SRCS := $(CORE_SRCS) arch/x86_64/fault.c platform/pc/early.c platform/pc/e820.c
ARM_SRCS := $(CORE_SRCS) arch/aarch64/fault.c platform/virt/early.c platform/virt/fdt.c
X86_C_OBJS := $(addprefix $(X86_DIR)/,$(X86_SRCS:.c=.o))
ARM_C_OBJS := $(addprefix $(ARM_DIR)/,$(ARM_SRCS:.c=.o))
X86_ENTRY := $(X86_DIR)/arch/x86_64/entry.o
ARM_ENTRY := $(ARM_DIR)/arch/aarch64/entry.o
X86_FAULT_ENTRY := $(X86_DIR)/arch/x86_64/entry-fault.o
ARM_FAULT_ENTRY := $(ARM_DIR)/arch/aarch64/entry-fault.o
FAULT_BSS_FLAG := -DPORTABLE_TEST_BSS=0xa5a5a5a5
TEST_RUNNER := tests/portable_boot.py
PC_DISK_TEST := tests/portable_pc_disk.py

.PHONY: all x86_64 aarch64 x86_64-disk run-x86_64 run-aarch64 run-x86_64-disk test test-qemu test-host test-disk-qemu
all: x86_64 aarch64
x86_64: $(X86_DIR)/kernel.elf $(X86_BOOT)
aarch64: $(ARM_DIR)/kernel.elf
x86_64-disk: $(X86_DISK)

$(X86_DIR)/%.o: $(SRC)/%.c $(RULES)
	@mkdir -p $(dir $@)
	$(CLANG) $(X86_FLAGS) -MMD -MP -c $< -o $@

$(ARM_DIR)/%.o: $(SRC)/%.c $(RULES)
	@mkdir -p $(dir $@)
	$(CLANG) $(ARM_FLAGS) -MMD -MP -c $< -o $@

$(X86_DIR)/core/kernel-fault.o: $(SRC)/core/kernel.c $(RULES)
	@mkdir -p $(dir $@)
	$(CLANG) $(X86_FLAGS) -DPORTABLE_TEST_EXCEPTION $(FAULT_BSS_FLAG) -MMD -MP -c $< -o $@

$(ARM_DIR)/core/kernel-fault.o: $(SRC)/core/kernel.c $(RULES)
	@mkdir -p $(dir $@)
	$(CLANG) $(ARM_FLAGS) -DPORTABLE_TEST_EXCEPTION $(FAULT_BSS_FLAG) -MMD -MP -c $< -o $@

$(X86_BOOT): $(PC_SRC)/boot.asm $(PC_SRC)/layout.def $(RULES)
	@mkdir -p $(dir $@)
	$(NASM) -f bin -I$(PC_SRC)/ -DKERNEL_BASE=$(X86_BASE) -DKERNEL_LIMIT=$(X86_LIMIT) $< -o $@

$(X86_DISK_BOOT): $(PC_SRC)/boot.asm $(PC_SRC)/layout.def $(PC_DISK_LAYOUT) $(PC_SRC)/disk_stage1.inc $(PC_SRC)/disk_stage2.inc $(RULES)
	@mkdir -p $(dir $@)
	$(NASM) -f bin -I$(PC_SRC)/ -DKERNEL_BASE=$(X86_BASE) -DKERNEL_LIMIT=$(X86_LIMIT) -DPC_DISK_BOOT $< -o $@

$(X86_DISK) $(X86_FAULT_DISK): $(X86_DIR)/%.img: $(X86_DIR)/%.elf $(X86_DISK_BOOT) $(PC_DISK_LAYOUT) $(PC_DISK_PACKER)
	$(PYTHON) $(PC_DISK_PACKER) $(X86_DISK_BOOT) $< $@ --base $(X86_BASE) --limit $(X86_LIMIT)

$(X86_FAULT_ENTRY) $(ARM_FAULT_ENTRY): ENTRY_TEST_FLAGS := $(FAULT_BSS_FLAG)

$(X86_ENTRY) $(X86_FAULT_ENTRY): $(SRC)/arch/x86_64/entry.asm $(RULES)
	@mkdir -p $(dir $@)
	$(NASM) -f elf64 $(ENTRY_TEST_FLAGS) $< -o $@

$(ARM_ENTRY) $(ARM_FAULT_ENTRY): $(SRC)/arch/aarch64/entry.S $(RULES)
	@mkdir -p $(dir $@)
	$(CLANG) --target=aarch64-unknown-none-elf $(ENTRY_TEST_FLAGS) -c $< -o $@

$(X86_DIR)/kernel.elf: $(X86_ENTRY) $(X86_C_OBJS) $(X86_DIR)/core/kernel.o
$(X86_DIR)/fault.elf: $(X86_FAULT_ENTRY) $(X86_C_OBJS) $(X86_DIR)/core/kernel-fault.o
$(X86_DIR)/kernel.elf $(X86_DIR)/fault.elf: $(SRC)/kernel.ld $(RULES)
	$(LLD) -m elf_x86_64 $(LINK_FLAGS) --defsym=KERNEL_BASE=$(X86_BASE) --defsym=KERNEL_LIMIT=$(X86_LIMIT) \
		-Map=$@.map $(filter %.o,$^) -o $@

$(ARM_DIR)/kernel.elf: $(ARM_ENTRY) $(ARM_C_OBJS) $(ARM_DIR)/core/kernel.o
$(ARM_DIR)/fault.elf: $(ARM_FAULT_ENTRY) $(ARM_C_OBJS) $(ARM_DIR)/core/kernel-fault.o
$(ARM_DIR)/kernel.elf $(ARM_DIR)/fault.elf: $(SRC)/kernel.ld $(RULES)
	$(LLD) -m aarch64elf $(LINK_FLAGS) --defsym=KERNEL_BASE=$(ARM_BASE) --defsym=KERNEL_LIMIT=$(ARM_LIMIT) \
		-Map=$@.map $(filter %.o,$^) -o $@

run-x86_64: x86_64
	$(PYTHON) $(TEST_RUNNER) x86_64 $(QEMU_X86) $(X86_DIR)/kernel.elf --boot-sector $(X86_BOOT) --run

run-aarch64: aarch64
	$(PYTHON) $(TEST_RUNNER) aarch64 $(QEMU_ARM) $(ARM_DIR)/kernel.elf --run

run-x86_64-disk: x86_64-disk
	$(PYTHON) $(TEST_RUNNER) x86_64 $(QEMU_X86) $(X86_DIR)/kernel.elf --disk-image $(X86_DISK) --run

test-qemu: all $(X86_DIR)/fault.elf $(ARM_DIR)/fault.elf
	$(PYTHON) $(TEST_RUNNER) x86_64 $(QEMU_X86) $(X86_DIR)/kernel.elf --boot-sector $(X86_BOOT) --nm $(LLVM_NM)
	$(PYTHON) $(TEST_RUNNER) aarch64 $(QEMU_ARM) $(ARM_DIR)/kernel.elf --nm $(LLVM_NM)
	$(PYTHON) $(TEST_RUNNER) x86_64 $(QEMU_X86) $(X86_DIR)/fault.elf --boot-sector $(X86_BOOT) --nm $(LLVM_NM) --fault
	$(PYTHON) $(TEST_RUNNER) aarch64 $(QEMU_ARM) $(ARM_DIR)/fault.elf --nm $(LLVM_NM) --fault

test-disk-qemu: $(X86_DISK) $(X86_FAULT_DISK)
	$(PYTHON) -B $(PC_DISK_TEST) $(QEMU_X86) $(LLVM_NM) $(X86_DISK_BOOT) $(X86_DISK) $(X86_FAULT_DISK) $(X86_DIR)/kernel.elf $(X86_DIR)/fault.elf

HOST_SYSROOT := $(shell if [ "$$(uname -s)" = Darwin ]; then xcrun --sdk macosx --show-sdk-path 2>/dev/null; fi)
HOST_SRCS := tests/portable_memory.c $(SRC)/core/memory.c $(SRC)/platform/pc/e820.c $(SRC)/platform/virt/fdt.c
HOST_DEPS := $(wildcard $(SRC)/include/*.h) $(SRC)/platform/pc/layout.def $(RULES)
HOST_TEST := $(OUT)/host/memory_test

$(HOST_TEST): $(HOST_SRCS) $(HOST_DEPS)
	@mkdir -p $(dir $@)
	$(CLANG) -std=c17 -Wall -Wextra -Werror -pedantic-errors -I$(SRC)/include \
		$(if $(HOST_SYSROOT),-isysroot $(HOST_SYSROOT)) -O1 -g -fno-omit-frame-pointer \
		-fsanitize=address,undefined -fno-sanitize-recover=undefined $(HOST_SRCS) -o $@

test-host: $(HOST_TEST)
	$(HOST_TEST)

test: test-host test-qemu test-disk-qemu

-include $(X86_C_OBJS:.o=.d) $(ARM_C_OBJS:.o=.d) \
         $(X86_DIR)/core/kernel.d $(ARM_DIR)/core/kernel.d \
         $(X86_DIR)/core/kernel-fault.d $(ARM_DIR)/core/kernel-fault.d
