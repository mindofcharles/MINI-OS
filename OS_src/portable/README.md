# Portable Kernel Bring-Up

This opt-in build runs a shared freestanding C17 core on two single-CPU QEMU profiles. It is separate from the default i386 build and does not produce or modify `mini_os.img`.

From the repository root, build with Clang, LLD, and NASM:

```sh
make -f OS_src/portable/Makefile
```

The images and link maps are written to `build/portable/`. The x86-64 target uses a firmware-loaded development sector with a QEMU-preloaded ELF. The AArch64 target uses a QEMU-preloaded ELF with its own entry adapter. The build does not require the i386 libraries or Mbed TLS.

Run either serial console with QEMU's `pc-i440fx-11.1` or `virt-11.1` machine model available:

```sh
make -f OS_src/portable/Makefile run-x86_64
make -f OS_src/portable/Makefile run-aarch64
```

The guest stops after reporting the result; use Ctrl+C to stop QEMU. Neither run attaches a network device. The 32 MiB setting identifies the tested development profiles, not a minimum memory requirement.

Run the host ASan/UBSan suite and four QEMU cases with Python 3 and `llvm-nm`:

```sh
make -f OS_src/portable/Makefile test
```

The same core checks the C entry state and validates physical RAM after subtracting firmware and live startup reservations. The PC adapter reads BIOS E820. The `virt` adapter reads a bounded FDT v17 memory description and its reservation block; it rejects unsupported `/reserved-memory` nodes. The early console addresses belong to the selected machine profiles.

The tests verify actual usable intervals against the linked image boundaries. The separate fault images write and read back a nonzero `.bss` sample before running the same clear loop as the normal images. They must confirm that clearing succeeded before reporting the expected synchronous exception and instruction address.

The exception handlers are fatal diagnostics on a valid bootstrap stack. Hardware interrupts, a physical page allocator, reclamation, independent disk loading, and scheduling are not implemented in these targets.
