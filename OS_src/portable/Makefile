# Invoke from the repository root; this build does not include the i386 Makefile.
.DEFAULT_GOAL := all
.DELETE_ON_ERROR:

SRC := OS_src/portable
OUT := build/portable
RULES := $(SRC)/Makefile

CLANG ?= clang
LLD ?= ld.lld
LLD_LINK ?= lld-link
NASM ?= nasm
PYTHON ?= python3
LLVM_NM ?= llvm-nm
QEMU_X86 ?= qemu-system-x86_64
QEMU_ARM ?= qemu-system-aarch64
UEFI_FIRMWARE ?= edk2-aarch64-code.fd

X86_DIR := $(OUT)/x86_64
ARM_DIR := $(OUT)/aarch64
X86_BASE := 0x00200000
X86_LIMIT := 0x00400000
ARM_BASE := 0x40200000
ARM_LIMIT := 0x40400000
ARM_PAYLOAD_MAX := 65536
X86_BOOT := $(X86_DIR)/boot-sector.bin
PC_SRC := $(SRC)/platform/pc
VIRT_SRC := $(SRC)/platform/virt
X86_DISK_BOOT := $(X86_DIR)/disk-bootstrap.bin
X86_DISK := $(X86_DIR)/kernel.img
X86_FAULT_DISK := $(X86_DIR)/fault.img
X86_STORAGE_DISK := $(X86_DIR)/storage.img
PC_DISK_LAYOUT := $(PC_SRC)/disk_layout.def
PC_DISK_PACKER := tools/mk_portable_pc_disk.py
PAYLOAD_PACKER := tools/portable_payload.py
UEFI_PACKER := tools/mk_portable_arm_uefi.py
UEFI_DIR := $(ARM_DIR)/uefi
UEFI_LOADER := $(UEFI_DIR)/BOOTAA64.EFI
UEFI_STALE_LOADER := $(UEFI_DIR)/BOOTAA64-stale.EFI
UEFI_BUSY_LOADER := $(UEFI_DIR)/BOOTAA64-busy.EFI
UEFI_IMAGE := $(ARM_DIR)/uefi.img
UEFI_FAULT_IMAGE := $(ARM_DIR)/uefi-fault.img
ARM_STORAGE_DISK := $(ARM_DIR)/uefi-storage.img
UEFI_TEST := tests/portable_arm_uefi.py

KERNEL_FLAGS := -std=c17 -ffreestanding -fno-pic -fno-stack-protector -mgeneral-regs-only \
                -O2 -Wall -Wextra -Werror -pedantic-errors -I$(SRC)/include
X86_FLAGS := --target=x86_64-unknown-none-elf -mno-red-zone $(KERNEL_FLAGS)
ARM_FLAGS := --target=aarch64-unknown-none-elf -mstrict-align $(KERNEL_FLAGS)
UEFI_FLAGS := --target=aarch64-pc-windows-msvc -mstrict-align $(KERNEL_FLAGS) \
              -fno-unwind-tables -fno-asynchronous-unwind-tables \
              -DARM_KERNEL_BASE=$(ARM_BASE) -DARM_KERNEL_LIMIT=$(ARM_LIMIT) -DARM_PAYLOAD_MAX=$(ARM_PAYLOAD_MAX)
LINK_FLAGS := -T $(SRC)/kernel.ld --orphan-handling=error --no-undefined -z max-page-size=4096

CORE_SRCS := core/memory.c core/runtime.c
X86_SRCS := $(CORE_SRCS) arch/x86_64/fault.c platform/pc/early.c platform/pc/e820.c
ARM_SRCS := $(CORE_SRCS) arch/aarch64/fault.c arch/aarch64/handoff.c platform/virt/early.c platform/virt/fdt.c
X86_C_OBJS := $(addprefix $(X86_DIR)/,$(X86_SRCS:.c=.o))
ARM_C_OBJS := $(addprefix $(ARM_DIR)/,$(ARM_SRCS:.c=.o))
VIRTIO_BLK_SRCS := drivers/block/virtio_pci.c drivers/block/virtio_blk.c
X86_STORAGE_SRCS := $(VIRTIO_BLK_SRCS) core/block.c core/storage_probe.c platform/pc/storage.c
X86_STORAGE_OBJS := $(addprefix $(X86_DIR)/,$(X86_STORAGE_SRCS:.c=.o))
ARM_STORAGE_SRCS := $(VIRTIO_BLK_SRCS) core/block.c core/storage_probe.c platform/virt/fdt_pci.c platform/virt/storage.c
ARM_STORAGE_OBJS := $(addprefix $(ARM_DIR)/,$(ARM_STORAGE_SRCS:.c=.o))
ARM_STORAGE_EARLY := $(ARM_DIR)/platform/virt/early-storage.o
DIYFS_SRCS := fs/diyfs/mount.c fs/diyfs/directory.c
DIYFS_OBJS := $(addprefix $(X86_DIR)/,$(DIYFS_SRCS:.c=.o)) $(addprefix $(ARM_DIR)/,$(DIYFS_SRCS:.c=.o))
UEFI_SRCS := $(CORE_SRCS) arch/aarch64/handoff.c platform/virt/fdt.c platform/uefi/memory.c platform/uefi/payload.c
UEFI_OBJS := $(addprefix $(UEFI_DIR)/,$(UEFI_SRCS:.c=.obj)) $(UEFI_DIR)/arch/aarch64/uefi_enter.obj
UEFI_MAIN := $(UEFI_DIR)/platform/uefi/boot.obj
UEFI_STALE_MAIN := $(UEFI_DIR)/platform/uefi/boot-stale.obj
UEFI_BUSY_MAIN := $(UEFI_DIR)/platform/uefi/boot-busy.obj
X86_ENTRY := $(X86_DIR)/arch/x86_64/entry.o
ARM_ENTRY := $(ARM_DIR)/arch/aarch64/entry.o
X86_FAULT_ENTRY := $(X86_DIR)/arch/x86_64/entry-fault.o
ARM_FAULT_ENTRY := $(ARM_DIR)/arch/aarch64/entry-fault.o
FAULT_BSS_FLAG := -DPORTABLE_TEST_BSS=0xa5a5a5a5
TEST_RUNNER := tests/portable_boot.py
PC_DISK_TEST := tests/portable_pc_disk.py
ARM_HANDOFF_FIXTURE := $(ARM_DIR)/handoff-fixture.bin
ARM_HANDOFF_TEST := tests/portable_arm_handoff.py

.PHONY: all x86_64 aarch64 x86_64-disk x86_64-storage run-x86_64 run-aarch64 run-x86_64-disk \
        aarch64-uefi aarch64-uefi-storage run-aarch64-uefi test-uefi-qemu \
        test test-qemu test-host test-disk-qemu test-arm-handoff-qemu test-storage-host test-storage-qemu \
        test-storage-pc-qemu test-storage-uefi-qemu test-diyfs-host
all: x86_64 aarch64
x86_64: $(X86_DIR)/kernel.elf $(X86_BOOT)
aarch64: $(ARM_DIR)/kernel.elf
x86_64-disk: $(X86_DISK)
x86_64-storage: $(X86_STORAGE_DISK)
aarch64-uefi: $(UEFI_IMAGE)
aarch64-uefi-storage: $(ARM_STORAGE_DISK)

$(X86_DIR)/%.o: $(SRC)/%.c $(RULES)
	@mkdir -p $(dir $@)
	$(CLANG) $(X86_FLAGS) -MMD -MP -c $< -o $@

$(ARM_DIR)/%.o: $(SRC)/%.c $(RULES)
	@mkdir -p $(dir $@)
	$(CLANG) $(ARM_FLAGS) $(ARM_OBJECT_FLAGS) -MMD -MP -c $< -o $@

$(ARM_DIR)/arch/aarch64/handoff.o: ARM_OBJECT_FLAGS := -DAARCH64_BOOT_IMPORT_ONLY

$(X86_DIR)/core/kernel-storage.o: $(SRC)/core/kernel.c $(RULES)
	@mkdir -p $(dir $@)
	$(CLANG) $(X86_FLAGS) -DPORTABLE_TEST_STORAGE -MMD -MP -c $< -o $@

$(ARM_DIR)/core/kernel-storage.o: $(SRC)/core/kernel.c
$(ARM_STORAGE_EARLY): $(VIRT_SRC)/early.c
$(ARM_DIR)/core/kernel-storage.o $(ARM_STORAGE_EARLY): $(RULES)
	@mkdir -p $(dir $@)
	$(CLANG) $(ARM_FLAGS) -DPORTABLE_TEST_STORAGE -MMD -MP -c $(filter %.c,$^) -o $@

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

$(X86_DISK) $(X86_FAULT_DISK) $(X86_STORAGE_DISK): $(X86_DIR)/%.img: $(X86_DIR)/%.elf $(X86_DISK_BOOT) $(PC_DISK_LAYOUT) $(PC_DISK_PACKER) $(PAYLOAD_PACKER)
	$(PYTHON) -B $(PC_DISK_PACKER) $(X86_DISK_BOOT) $< $@ --base $(X86_BASE) --limit $(X86_LIMIT)

$(UEFI_DIR)/%.obj: $(SRC)/%.c $(RULES)
	@mkdir -p $(dir $@)
	$(CLANG) $(UEFI_FLAGS) -MMD -MP -c $< -o $@

$(UEFI_DIR)/arch/aarch64/uefi_enter.obj: $(SRC)/arch/aarch64/uefi_enter.S $(RULES)
	@mkdir -p $(dir $@)
	$(CLANG) --target=aarch64-pc-windows-msvc -c $< -o $@

$(UEFI_STALE_MAIN): UEFI_TEST_FLAGS := -DPORTABLE_UEFI_STALE_TEST
$(UEFI_BUSY_MAIN): UEFI_TEST_FLAGS := -DPORTABLE_UEFI_BUSY_TEST
$(UEFI_STALE_MAIN) $(UEFI_BUSY_MAIN): $(SRC)/platform/uefi/boot.c $(RULES)
	@mkdir -p $(dir $@)
	$(CLANG) $(UEFI_FLAGS) $(UEFI_TEST_FLAGS) -MMD -MP -c $< -o $@

$(UEFI_LOADER): $(UEFI_MAIN)
$(UEFI_STALE_LOADER): $(UEFI_STALE_MAIN)
$(UEFI_BUSY_LOADER): $(UEFI_BUSY_MAIN)
$(UEFI_LOADER) $(UEFI_STALE_LOADER) $(UEFI_BUSY_LOADER): $(UEFI_OBJS) $(RULES)
	$(LLD_LINK) /subsystem:efi_application /machine:arm64 /entry:efi_main /nodefaultlib /timestamp:0 \
		/out:$@ $(filter %.obj,$^)

$(UEFI_IMAGE): $(ARM_DIR)/kernel.elf
$(UEFI_FAULT_IMAGE): $(ARM_DIR)/fault.elf
$(ARM_STORAGE_DISK): $(ARM_DIR)/storage.elf
$(UEFI_IMAGE) $(UEFI_FAULT_IMAGE) $(ARM_STORAGE_DISK): $(UEFI_LOADER) $(UEFI_PACKER) $(PAYLOAD_PACKER) $(RULES)
	$(PYTHON) -B $(UEFI_PACKER) $(UEFI_LOADER) $(filter %.elf,$^) $@ \
		--base $(ARM_BASE) --limit $(ARM_LIMIT) --max-bytes $(ARM_PAYLOAD_MAX)

$(X86_FAULT_ENTRY) $(ARM_FAULT_ENTRY): ENTRY_TEST_FLAGS := $(FAULT_BSS_FLAG)

$(X86_ENTRY) $(X86_FAULT_ENTRY): $(SRC)/arch/x86_64/entry.asm $(RULES)
	@mkdir -p $(dir $@)
	$(NASM) -f elf64 $(ENTRY_TEST_FLAGS) $< -o $@

$(ARM_ENTRY) $(ARM_FAULT_ENTRY): $(SRC)/arch/aarch64/entry.S $(SRC)/include/aarch64_boot.h $(RULES)
	@mkdir -p $(dir $@)
	$(CLANG) --target=aarch64-unknown-none-elf -I$(SRC)/include $(ENTRY_TEST_FLAGS) -c $< -o $@

$(X86_DIR)/kernel.elf: $(X86_ENTRY) $(X86_C_OBJS) $(X86_DIR)/core/kernel.o
$(X86_DIR)/fault.elf: $(X86_FAULT_ENTRY) $(X86_C_OBJS) $(X86_DIR)/core/kernel-fault.o
$(X86_DIR)/storage.elf: $(X86_ENTRY) $(X86_C_OBJS) $(X86_STORAGE_OBJS) $(X86_DIR)/core/kernel-storage.o
$(X86_DIR)/kernel.elf $(X86_DIR)/fault.elf $(X86_DIR)/storage.elf: $(SRC)/kernel.ld $(RULES)
	$(LLD) -m elf_x86_64 $(LINK_FLAGS) --defsym=KERNEL_BASE=$(X86_BASE) --defsym=KERNEL_LIMIT=$(X86_LIMIT) \
		-Map=$@.map $(filter %.o,$^) -o $@

$(ARM_DIR)/kernel.elf: $(ARM_ENTRY) $(ARM_C_OBJS) $(ARM_DIR)/core/kernel.o
$(ARM_DIR)/fault.elf: $(ARM_FAULT_ENTRY) $(ARM_C_OBJS) $(ARM_DIR)/core/kernel-fault.o
$(ARM_DIR)/storage.elf: $(ARM_ENTRY) $(filter-out $(ARM_DIR)/platform/virt/early.o,$(ARM_C_OBJS)) \
                       $(ARM_STORAGE_EARLY) $(ARM_STORAGE_OBJS) $(ARM_DIR)/core/kernel-storage.o
$(ARM_DIR)/kernel.elf $(ARM_DIR)/fault.elf $(ARM_DIR)/storage.elf: $(SRC)/kernel.ld $(RULES)
	$(LLD) -m aarch64elf $(LINK_FLAGS) --defsym=KERNEL_BASE=$(ARM_BASE) --defsym=KERNEL_LIMIT=$(ARM_LIMIT) \
		-Map=$@.map $(filter %.o,$^) -o $@

run-x86_64: x86_64
	$(PYTHON) $(TEST_RUNNER) x86_64 $(QEMU_X86) $(X86_DIR)/kernel.elf --boot-sector $(X86_BOOT) --run

run-aarch64: aarch64
	$(PYTHON) $(TEST_RUNNER) aarch64 $(QEMU_ARM) $(ARM_DIR)/kernel.elf --run

run-x86_64-disk: x86_64-disk
	$(PYTHON) $(TEST_RUNNER) x86_64 $(QEMU_X86) $(X86_DIR)/kernel.elf --disk-image $(X86_DISK) --run

run-aarch64-uefi: aarch64-uefi
	$(PYTHON) -B $(UEFI_TEST) run $(QEMU_ARM) "$(UEFI_FIRMWARE)" $(UEFI_IMAGE)

test-uefi-qemu: $(UEFI_IMAGE) $(UEFI_FAULT_IMAGE) $(UEFI_STALE_LOADER) $(UEFI_BUSY_LOADER)
	$(PYTHON) -B $(UEFI_TEST) test $(QEMU_ARM) "$(UEFI_FIRMWARE)" $(LLVM_NM) $(UEFI_IMAGE) $(UEFI_FAULT_IMAGE) \
		$(UEFI_LOADER) $(UEFI_STALE_LOADER) $(UEFI_BUSY_LOADER) $(ARM_DIR)/kernel.elf $(ARM_DIR)/fault.elf

test-qemu: all $(X86_DIR)/fault.elf $(ARM_DIR)/fault.elf
	$(PYTHON) $(TEST_RUNNER) x86_64 $(QEMU_X86) $(X86_DIR)/kernel.elf --boot-sector $(X86_BOOT) --nm $(LLVM_NM)
	$(PYTHON) $(TEST_RUNNER) aarch64 $(QEMU_ARM) $(ARM_DIR)/kernel.elf --nm $(LLVM_NM)
	$(PYTHON) $(TEST_RUNNER) x86_64 $(QEMU_X86) $(X86_DIR)/fault.elf --boot-sector $(X86_BOOT) --nm $(LLVM_NM) --fault
	$(PYTHON) $(TEST_RUNNER) aarch64 $(QEMU_ARM) $(ARM_DIR)/fault.elf --nm $(LLVM_NM) --fault

test-disk-qemu: $(X86_DISK) $(X86_FAULT_DISK)
	$(PYTHON) -B $(PC_DISK_TEST) $(QEMU_X86) $(LLVM_NM) $(X86_DISK_BOOT) $(X86_DISK) $(X86_FAULT_DISK) $(X86_DIR)/kernel.elf $(X86_DIR)/fault.elf

test-storage-pc-qemu: $(X86_STORAGE_DISK) $(X86_DISK)
	$(PYTHON) -B tests/portable_storage.py x86_64 $(QEMU_X86) $(LLVM_NM) $(X86_STORAGE_DISK) $(X86_DIR)/storage.elf \
		$(X86_DISK) $(X86_DIR)/kernel.elf

test-storage-uefi-qemu: $(ARM_STORAGE_DISK) $(UEFI_IMAGE)
	$(PYTHON) -B tests/portable_storage.py aarch64 $(QEMU_ARM) $(LLVM_NM) $(ARM_STORAGE_DISK) $(ARM_DIR)/storage.elf \
		$(UEFI_IMAGE) $(ARM_DIR)/kernel.elf --firmware "$(UEFI_FIRMWARE)" --loader $(UEFI_LOADER)

test-storage-qemu: test-storage-pc-qemu test-storage-uefi-qemu

$(ARM_DIR)/handoff-fixture.o: tests/portable_arm_fixture.S $(SRC)/include/aarch64_boot.h $(RULES)
	@mkdir -p $(dir $@)
	$(CLANG) --target=aarch64-unknown-none-elf -I$(SRC)/include -DPORTABLE_ARM_IMAGE_BASE=$(ARM_BASE) -c $< -o $@

$(ARM_HANDOFF_FIXTURE): $(ARM_DIR)/handoff-fixture.o $(RULES)
	$(LLD) -m aarch64elf --image-base=0 -Ttext=0 --oformat=binary $< -o $@

test-arm-handoff-qemu: $(ARM_HANDOFF_FIXTURE) $(ARM_DIR)/kernel.elf $(ARM_DIR)/fault.elf
	$(PYTHON) -B $(ARM_HANDOFF_TEST) $(QEMU_ARM) $(LLVM_NM) $(ARM_HANDOFF_FIXTURE) $(ARM_DIR)/kernel.elf $(ARM_DIR)/fault.elf

HOST_SYSROOT := $(shell if [ "$$(uname -s)" = Darwin ]; then xcrun --sdk macosx --show-sdk-path 2>/dev/null; fi)
HOST_SRCS := tests/portable_memory.c $(SRC)/core/memory.c $(SRC)/platform/pc/e820.c $(SRC)/platform/virt/fdt.c
HOST_ARM_SRCS := tests/portable_arm_handoff.c $(SRC)/core/memory.c $(SRC)/arch/aarch64/handoff.c $(SRC)/platform/uefi/memory.c
HOST_BLOCK_SRCS := tests/portable_block.c $(SRC)/core/block.c
HOST_VIRTIO_BLK_SRCS := tests/portable_virtio_blk.c $(SRC)/core/block.c $(addprefix $(SRC)/,$(VIRTIO_BLK_SRCS))
HOST_VIRT_PCI_SRCS := tests/portable_virt_pci.c $(VIRT_SRC)/fdt_pci.c
HOST_DIYFS_SRCS := $(addprefix $(SRC)/,$(DIYFS_SRCS)) $(SRC)/core/block.c
HOST_DIYFS_DEPS := $(addprefix $(SRC)/include/,diyfs.h block.h boot_endian.h) \
                   $(addprefix $(SRC)/fs/diyfs/,layout.h io.h) OS_src/kernel/fs/layout.def $(RULES)
HOST_DEPS := $(wildcard $(SRC)/include/*.h) $(PC_SRC)/layout.def $(VIRT_SRC)/fdt_internal.h $(RULES)
HOST_TEST := $(OUT)/host/memory_test
HOST_ARM_TEST := $(OUT)/host/aarch64_handoff_test
HOST_BLOCK_TEST := $(OUT)/host/block_test
HOST_VIRTIO_BLK_TEST := $(OUT)/host/virtio_blk_test
HOST_VIRT_PCI_TEST := $(OUT)/host/virt_fdt_pci_test
HOST_DIYFS_TESTS := $(OUT)/host/diyfs_mount_test $(OUT)/host/diyfs_directory_test
HOST_FLAGS := -std=c17 -Wall -Wextra -Werror -pedantic-errors -I$(SRC)/include \
              $(if $(HOST_SYSROOT),-isysroot $(HOST_SYSROOT)) -O1 -g -fno-omit-frame-pointer \
              -fsanitize=address,undefined -fno-sanitize-recover=undefined

$(HOST_TEST): $(HOST_SRCS) $(HOST_DEPS)
	@mkdir -p $(dir $@)
	$(CLANG) $(HOST_FLAGS) $(HOST_SRCS) -o $@

$(HOST_ARM_TEST): $(HOST_ARM_SRCS) $(HOST_DEPS)
	@mkdir -p $(dir $@)
	$(CLANG) $(HOST_FLAGS) $(HOST_ARM_SRCS) -o $@

$(HOST_BLOCK_TEST): $(HOST_BLOCK_SRCS) $(SRC)/include/block.h $(RULES)
	@mkdir -p $(dir $@)
	$(CLANG) $(HOST_FLAGS) $(HOST_BLOCK_SRCS) -o $@

$(HOST_VIRTIO_BLK_TEST): $(HOST_VIRTIO_BLK_SRCS) $(addprefix $(SRC)/include/,block.h virtio_pci.h virtio_blk.h) $(RULES)
	@mkdir -p $(dir $@)
	$(CLANG) $(HOST_FLAGS) $(HOST_VIRTIO_BLK_SRCS) -o $@

$(HOST_VIRT_PCI_TEST): $(HOST_VIRT_PCI_SRCS) $(HOST_DEPS) $(VIRT_SRC)/pci.h
	@mkdir -p $(dir $@)
	$(CLANG) $(HOST_FLAGS) -I$(VIRT_SRC) $(HOST_VIRT_PCI_SRCS) -o $@

$(HOST_DIYFS_TESTS): $(OUT)/host/diyfs_%_test: tests/portable_diyfs_%.c $(HOST_DIYFS_SRCS) $(HOST_DIYFS_DEPS)
	@mkdir -p $(dir $@)
	$(CLANG) $(HOST_FLAGS) $(filter %.c,$^) -o $@

test-diyfs-host: $(HOST_DIYFS_TESTS) $(DIYFS_OBJS)
	$(OUT)/host/diyfs_mount_test
	$(OUT)/host/diyfs_directory_test

test-storage-host: $(HOST_BLOCK_TEST) $(HOST_VIRTIO_BLK_TEST) $(HOST_VIRT_PCI_TEST) $(X86_STORAGE_OBJS) $(ARM_STORAGE_OBJS)
	$(HOST_BLOCK_TEST)
	$(HOST_VIRTIO_BLK_TEST)
	$(HOST_VIRT_PCI_TEST)

test-host: $(HOST_TEST) $(HOST_ARM_TEST) test-storage-host test-diyfs-host
	$(HOST_TEST)
	$(HOST_ARM_TEST)

test: test-host test-qemu test-disk-qemu test-arm-handoff-qemu test-storage-pc-qemu

-include $(X86_C_OBJS:.o=.d) $(ARM_C_OBJS:.o=.d) \
         $(X86_STORAGE_OBJS:.o=.d) $(ARM_STORAGE_OBJS:.o=.d) $(X86_DIR)/core/kernel-storage.d \
         $(DIYFS_OBJS:.o=.d) \
         $(ARM_DIR)/core/kernel-storage.d $(ARM_STORAGE_EARLY:.o=.d) \
         $(X86_DIR)/core/kernel.d $(ARM_DIR)/core/kernel.d \
         $(X86_DIR)/core/kernel-fault.d $(ARM_DIR)/core/kernel-fault.d \
         $(UEFI_OBJS:.obj=.d) $(UEFI_MAIN:.obj=.d) $(UEFI_STALE_MAIN:.obj=.d) $(UEFI_BUSY_MAIN:.obj=.d)
