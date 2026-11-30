#!/usr/bin/env python3
"""Start the explicit portable-kernel development profiles and check the serial output."""

import argparse
import os
import re
import selectors
import subprocess
import sys
import time


PREFIX = "MINI_OS_PORTABLE: "
PC_DISK_PREFIX = "MINI_OS_PC_DISK: "
TERMINAL_PREFIXES = tuple(prefix.encode() for prefix in (
    PREFIX + "boot OK", PREFIX + "boot failed:", PREFIX + "x86_64 exception ",
    PREFIX + "aarch64 exception ", PC_DISK_PREFIX + "failed: ", "MINI_OS_ARM_UEFI: failed: ",
))


def qemu_command(args: argparse.Namespace, memory: str = "32M", *, preload_arm: bool = True) -> list[str]:
    command = [
        args.qemu, "-accel", "tcg", "-m", memory, "-smp", "1", "-display", "none",
        "-serial", "stdio", "-monitor", "none", "-nic", "none", "-no-reboot", "-no-shutdown",
    ]
    if args.arch == "x86_64":
        image = args.disk_image or args.boot_sector
        command += [
            "-M", "pc-i440fx-11.1", "-cpu", "qemu64", "-boot", "order=c",
            "-drive", f"file={image},if=ide,format=raw,snapshot=on",
        ]
        if args.disk_image is None:
            command += ["-device", f"loader,file={args.kernel}"]
    else:
        command += [
            "-M", "virt-11.1,secure=off,virtualization=off", "-cpu", "cortex-a57",
        ]
        if preload_arm:
            command += ["-device", f"loader,file={args.kernel},cpu-num=0"]
    return command


def capture(command: list[str], *, settle_after_terminal: float = 0) -> list[str]:
    process = subprocess.Popen(
        command, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.STDOUT
    )
    output = bytearray()
    assert process.stdout is not None
    try:
        with selectors.DefaultSelector() as selector:
            selector.register(process.stdout, selectors.EVENT_READ)
            deadline = time.monotonic() + 8
            terminal_seen = False
            while time.monotonic() < deadline and selector.select(max(0, deadline - time.monotonic())):
                chunk = os.read(process.stdout.fileno(), 4096)
                if not chunk:
                    break
                output.extend(chunk)
                if len(output) > 65536:
                    raise RuntimeError("excessive QEMU output")
                full_lines = output.split(b"\n")[:-1]
                if not terminal_seen and any(line.startswith(TERMINAL_PREFIXES) for line in full_lines):
                    if not settle_after_terminal:
                        break
                    terminal_seen = True
                    deadline = min(deadline, time.monotonic() + settle_after_terminal)
    finally:
        if process.poll() is None:
            process.terminate()
            try:
                process.wait(timeout=2)
            except subprocess.TimeoutExpired:
                process.kill()
                process.wait(timeout=2)
        process.stdout.close()

    return output.decode("utf-8", errors="replace").splitlines()


def symbols(nm: str, kernel: str) -> dict[str, int]:
    output = subprocess.run([nm, "--defined-only", kernel], check=True,
                            capture_output=True, text=True, timeout=8).stdout
    wanted = {"__image_start", "__image_end", "arch_test_exception"}
    result = {}
    for line in output.splitlines():
        fields = line.split()
        if len(fields) == 3 and fields[2] in wanted:
            result[fields[2]] = int(fields[0], 16)
    if result.keys() != wanted:
        raise RuntimeError(f"missing ELF symbols: {sorted(wanted - result.keys())}")
    return result


def verify(args: argparse.Namespace, lines: list[str], *, entry: str | None = None,
           spans: list[tuple[int, int]] | None = None) -> None:
    names = symbols(args.nm, args.kernel)
    start, end = names["__image_start"], names["__image_end"]
    x86 = args.arch == "x86_64"
    if entry is None:
        entry = "x86_64 PC entry" if x86 else "aarch64 virt entry"
    expected_start, limit = (0x200000, 0x400000) if x86 else (0x40200000, 0x40400000)
    if start != expected_start or not start < end <= limit:
        raise RuntimeError("unexpected loaded ELF bounds")

    if args.disk_image:
        startup = [line for line in lines if line.startswith((PC_DISK_PREFIX, PREFIX))]
        if (startup[:1] != [PC_DISK_PREFIX + "loaded"]
                or any(line.startswith(PC_DISK_PREFIX) for line in startup[1:])):
            raise RuntimeError("missing or out-of-order disk loader completion")

    logs = [line.removeprefix(PREFIX) for line in lines if line.startswith(PREFIX)]
    expected_prefix = [entry, "C entry OK", "memory handoff OK"]
    if logs[:3] != expected_prefix:
        raise RuntimeError("missing or out-of-order startup diagnostics")
    if spans is None:
        spans = ([(0x100000, start), (end, 0x1FE0000)] if x86
                 else [(0x40100000, start), (end, 0x42000000)])
    ranges = [f"usable {begin:#018x} {finish:#018x}" for begin, finish in spans]
    if logs[3:3 + len(ranges)] != ranges:
        raise RuntimeError("usable ranges do not match firmware RAM minus the startup reservations")
    result = logs[3 + len(ranges):]

    if not args.fault:
        if result != ["boot OK"]:
            raise RuntimeError("missing normal boot completion or unexpected exception")
        return

    if result[:1] != ["BSS clear OK"]:
        raise RuntimeError("missing proof that startup cleared a nonzero BSS sample")
    pc = names["arch_test_exception"]
    trap = ("x86_64 exception vector=0x0000000000000006 error=0x0000000000000000 "
            if x86 else "aarch64 exception ec=0x000000000000003c "
            "syndrome=0x00000000f2000042 slot=0x0000000000000004 ")
    if result[1:] != ["exception test", trap + f"pc={pc:#018x}"]:
        raise RuntimeError("controlled exception did not report the expected cause and PC")


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("arch", choices=("x86_64", "aarch64"))
    parser.add_argument("qemu")
    parser.add_argument("kernel")
    media = parser.add_mutually_exclusive_group()
    media.add_argument("--boot-sector")
    media.add_argument("--disk-image")
    parser.add_argument("--nm", default="llvm-nm")
    parser.add_argument("--fault", action="store_true")
    parser.add_argument("--run", action="store_true", help="leave QEMU running with the serial console")
    args = parser.parse_args()
    if (args.arch == "x86_64") != bool(args.boot_sector or args.disk_image):
        parser.error("x86_64 requires a boot sector or disk image; aarch64 takes neither")
    if any("," in path for path in [args.kernel, args.boot_sector or "", args.disk_image or ""]):
        parser.error("image paths cannot contain a comma")

    command = qemu_command(args)
    if args.run:
        return subprocess.call(command)
    try:
        lines = capture(command)
        print("\n".join(lines), flush=True)
        verify(args, lines)
    except (OSError, RuntimeError, subprocess.SubprocessError, ValueError) as error:
        print(f"portable boot: {error}", file=sys.stderr)
        return 1
    print(f"{args.arch} {'exception' if args.fault else 'boot'}: PASS")
    return 0


if __name__ == "__main__":
    sys.exit(main())
