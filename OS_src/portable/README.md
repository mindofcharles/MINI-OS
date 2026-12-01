# Portable Kernel Bring-Up

This opt-in build runs a shared freestanding C17 core on two single-CPU QEMU profiles. It is separate from the default i386 build and does not produce or modify `mini_os.img`.

From the repository root, build with Clang, LLD, and NASM:

```sh
make -f OS_src/portable/Makefile
```

The ELFs and link maps are written to `build/portable/`. The build does not require the i386 libraries or Mbed TLS.

## x86-64 Disk Boot

Build `build/portable/x86_64/kernel.img` with Python 3 and run it on QEMU's `pc-i440fx-11.1` profile:

```sh
make -f OS_src/portable/Makefile x86_64-disk
make -f OS_src/portable/Makefile run-x86_64-disk
```

Only the disk image is passed to QEMU as boot media. The first sector uses the BIOS boot drive to read the rest of the bootstrap. That code checks E820 coverage for its staging area, the page tables, and the complete linked kernel window at `[0x00200000, 0x00400000)`. It reads the kernel into a 64 KiB staging area at `0x00010000`, checks its CRC-32 and verifies A20, then copies the initialized bytes to the linked address and enters long mode. Kernel entry still clears `.bss`.

The disk layout uses 512-byte sectors. LBA 0 is the boot sector, LBAs 1–3 are the second stage, LBA 4 holds a 12-byte little-endian header (`MOS1`, initialized byte count, CRC-32), and the payload starts at LBA 5. The host packer checks the ELF load segments against the link window, including their uninitialized memory spans, and preserves the spacing between segments. The CRC covers the payload bytes only, excluding sector padding. This detects accidental corruption; it is not authentication.

The boot-only image uses BIOS reads on the selected PC IDE profile and does not mount DIY-FS or provide runtime storage.

## AArch64 UEFI Disk Boot

Build a standalone GPT/FAT32 disk image with Python 3 and LLVM's COFF linker, `lld-link`:

```sh
make -f OS_src/portable/Makefile aarch64-uefi
make -f OS_src/portable/Makefile run-aarch64-uefi
```

The raw disk is `build/portable/aarch64/uefi.img`. The run target uses QEMU's `virt-11.1` machine with Cortex-A57, one CPU, 128 MiB of RAM, ACPI disabled, and EDK II. QEMU looks for `edk2-aarch64-code.fd` by default; set `UEFI_FIRMWARE` to the path of a compatible firmware image if your QEMU distribution installs it elsewhere. The firmware and disk are the only boot inputs; QEMU does not preload the kernel.

Firmware starts `EFI/BOOT/BOOTAA64.EFI` from the EFI system partition. The loader reads `EFI/MINIOS/KERNEL.BIN` from that same volume, checks the AArch64 payload length and CRC-32, and preserves the kernel, device tree and handoff memory using the final EFI memory map. It exits firmware services, switches to the kernel's EL1 MMU-off entry state, and enters the same kernel tested by direct loading. CRC-32 detects accidental corruption; neither Secure Boot nor EFI Runtime Services is implemented.

The 128 MiB setting is the tested EDK II profile, not a minimum requirement for the C kernel. The boot-only image does not require DIY-FS or provide runtime storage.

## Read-Only Runtime Storage

The optional storage images use the existing BIOS and UEFI loaders. After the kernel validates the memory handoff, the same VirtIO PCI block code reads a separate, modern read-only data disk at `00:05.0`. It does not read the boot drive for data, support writes, or mount a filesystem. The tested device uses 512-byte logical blocks. On AArch64, the kernel validates the PCI windows from the handed-off device tree without using it to expand the usable RAM reported by EFI.

- `make -f OS_src/portable/Makefile x86_64-storage` builds `build/portable/x86_64/storage.img`.
- `make -f OS_src/portable/Makefile aarch64-uefi-storage` builds `build/portable/aarch64/uefi-storage.img` with the same EFI executable as the boot-only image.

Run `make -f OS_src/portable/Makefile test-storage-qemu` with EDK II available to exercise both profiles. The tests compare whole blocks, verify a partial read followed by a successful read, reject unsupported or missing devices without falling back to a decoy, and check that boot and data images are unchanged. Use `test-storage-pc-qemu` or `test-storage-uefi-qemu` to run only one profile.

## Direct Load Baseline

The original x86-64 development sector and the AArch64 entry adapter can still be run with a QEMU-preloaded ELF. They help diagnose kernel entry independently of the disk loader:

```sh
make -f OS_src/portable/Makefile run-x86_64
make -f OS_src/portable/Makefile run-aarch64
```

The guests stop after reporting the result; use Ctrl+C to stop QEMU. None of these runs attaches a network device. The 32 MiB setting identifies the tested development profiles, not a minimum memory requirement.

## AArch64 Boot Handoff

The AArch64 ELF keeps its direct-load entry and exposes a separate entry at offset 4 for a bootloader. The latter accepts a versioned record containing a physical memory description and a bounded DTB reference. The selected `virt` profiles require both inputs in the first 32 MiB of RAM and outside the linked kernel window. The record may describe RAM above that limit. The kernel checks that the image, record page and DTB pages remain reserved. It uses the supplied memory map and the DTB's explicit reservations, without treating the DTB's RAM nodes as another source of free memory.

The EFI memory converter admits ordinary conventional memory and verifies that live loader allocations are backed by the accepted map. Separate synthetic-loader tests exercise the entry and its error paths without requiring UEFI firmware.

## Verification

Run the host ASan/UBSan suites, the direct-load QEMU baselines, the PC disk boot and storage regressions, and the AArch64 handoff tests with Python 3 and `llvm-nm`:

```sh
make -f OS_src/portable/Makefile test
```

Run just the storage host tests with `make -f OS_src/portable/Makefile test-storage-host`. This compiles the shared code for both kernel targets and runs the memory-backed block, VirtIO device model, and AArch64 device-tree parser tests under ASan and UBSan. The default boot-only images do not link a runtime disk driver.

Run `make -f OS_src/portable/Makefile test-diyfs-host` to test the read-only DIY-FS mount with ASan and UBSan and compile it for both kernel targets. The test checks the volume metadata and root FAT chain. It is not yet linked into the boot or storage probe images. To check a clean legacy image on the host, pass its path to `build/portable/host/diyfs_mount_test`; the test opens it read-only.

Run the UEFI disk-boot regression separately with EDK II available:

```sh
make -f OS_src/portable/Makefile test-uefi-qemu
```

The UEFI suite checks both GPT copies, verifies that the normal and fault disks contain the identical EFI loader, and boots both without preloading either kernel. It exercises a stale MapKey retry and independently checks the kernel's usable ranges against the accepted map. Missing, malformed or corrupt payloads, unavailable or oversized device trees, and a busy kernel load window stop before kernel entry.

The same core checks the C entry state and validates physical RAM after subtracting firmware and live startup reservations. The PC adapter reads BIOS E820. The direct-load `virt` adapter uses a bounded FDT v17 memory description; the UEFI route takes RAM from the accepted EFI map. Both honor the FDT reservation block and reject unsupported `/reserved-memory` nodes. The early console addresses belong to the selected machine profiles.

The tests verify actual usable intervals against the linked image boundaries. The separate fault images write and read back a nonzero `.bss` sample before running the same clear loop as the normal images. They must confirm that clearing succeeded before reporting the expected synchronous exception and instruction address. The two PC disks use identical bootstrap bytes and produce different kernel results without preloading either kernel. The disk suite also checks exact staging capacity and rejects missing, truncated, oversized, or damaged inputs and insufficient RAM before kernel entry.

The exception handlers are fatal diagnostics on a valid bootstrap stack. Hardware interrupts, a physical page allocator, reclamation, and scheduling are not implemented in these targets.
