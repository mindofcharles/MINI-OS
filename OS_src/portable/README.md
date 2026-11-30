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

This path uses BIOS reads on the selected PC IDE profile and does not mount DIY-FS or provide storage services after kernel entry. AArch64 disk boot is not yet implemented.

## Direct Load Baseline

The original x86-64 development sector and the AArch64 entry adapter can still be run with a QEMU-preloaded ELF. They help diagnose kernel entry independently of the disk loader:

```sh
make -f OS_src/portable/Makefile run-x86_64
make -f OS_src/portable/Makefile run-aarch64
```

The guests stop after reporting the result; use Ctrl+C to stop QEMU. None of these runs attaches a network device. The 32 MiB setting identifies the tested development profiles, not a minimum memory requirement.

## Verification

Run the host ASan/UBSan suite, the direct-load QEMU baselines, and the PC disk regression with Python 3 and `llvm-nm`:

```sh
make -f OS_src/portable/Makefile test
```

The same core checks the C entry state and validates physical RAM after subtracting firmware and live startup reservations. The PC adapter reads BIOS E820. The `virt` adapter reads a bounded FDT v17 memory description and its reservation block; it rejects unsupported `/reserved-memory` nodes. The early console addresses belong to the selected machine profiles.

The tests verify actual usable intervals against the linked image boundaries. The separate fault images write and read back a nonzero `.bss` sample before running the same clear loop as the normal images. They must confirm that clearing succeeded before reporting the expected synchronous exception and instruction address. The two PC disks use identical bootstrap bytes and produce different kernel results without preloading either kernel. The disk suite also checks exact staging capacity and rejects missing, truncated, oversized, or damaged inputs and insufficient RAM before kernel entry.

The exception handlers are fatal diagnostics on a valid bootstrap stack. Hardware interrupts, a physical page allocator, reclamation, and scheduling are not implemented in these targets.
