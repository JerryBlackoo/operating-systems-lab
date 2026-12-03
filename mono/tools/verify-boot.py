#!/usr/bin/env python3
"""Check the real dual-architecture kernel through QEMU serial, not timing alone."""
import argparse
import os
from pathlib import Path
import re
import selectors
import subprocess
import sys
import tempfile
import time


def verify(args):
    command = args.command[1:] if args.command[:1] == ["--"] else args.command
    started = time.monotonic()
    shell_ms = None
    proc = subprocess.Popen(command, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                            stderr=subprocess.STDOUT)
    transcript = bytearray()
    deadline = time.monotonic() + args.timeout
    # Each response has evidence that's different from the typed command.
    stages = [
        (b"sh> ", b"help\n"),
        (b"commands: help ps cat echo fork_test mkdir exit", b"cat /motd\n"),
        (b"Welcome to operating-systems-lab", b"mkdir /smoke-dir\n"),
        (b"mkdir: ok", b"fork_test\n"),
        (b"fork_test: waitpid returned exit status 23", b"echo one two > /tmp/piped\n"),
        (b"sh> ", b"cat /tmp/piped | wc\n"),
        (b"wc: 2 words", b"echo background &\n"),
        (b"job started", b"wait\n"),
        (b"jobs: waited", b"stress\n" if args.trace else None),
    ]
    if args.trace:
        stages.extend(((b"stress: 128 fork/wait cycles with fd cleanup and stable pages", b"trace dump\n"),
                       (b"trace: summary complete", None)))
    required = [
        b"[mem] selftest: pages returned", b"[vm] selftest map/unmap ok",
        b"[verify] heap slab and large allocation lifecycle ok",
        b"[verify] VMA guard and small user pages ok",
        b"[verify] user heap grow shrink regrow ok",
        b"[verify] shared zero and access-bit second chance ok",
        b"[verify] PID wrap skips live process IDs",
        b"[verify] orphan adopted and reaped by init shell",
        b"[verify] COW references and copy_to_user isolation ok",
        b"[bio] pattern rw ok",
        b"[verify] pipe backpressure EOF and closed-reader errors ok",
        b"[verify] ELF rejected invalid file and ran /bin/hello with argv",
        b"[elf] file executable received argv and writable data",
        b"[verify] VFS relative paths permissions devfs and shared descriptors ok", b"[sync] prodcons ok count=1000",
        b"[verify] lifecycle rollback ok exec=", b"[verify] mapping ownership and rollback ok",
        b"[verify] semaphore FIFO and handoff ok rounds=4",
        b"[verify] mutex condition completion rwlock ok rounds=32",
        b"[verify] scheduler policy ordering and duplicate wake ok",
        b"[verify] timer queue worker-a slept at least 3 ticks",
        b"[verify] timer queue worker-b slept at least 3 ticks",
        b"[verify] scheduler worker-a dispatches=", b"[verify] scheduler worker-b dispatches=",
        b"fork_test: child", b"fork_test: parent", b"fork_test: waitpid returned exit status 23",
        b"[verify] user copy permissions and cross-page isolation ok",
        b"[verify] syscall bad pointers rejected without consuming file data",
    ]
    if not args.release:
        required.extend((b"faulttest: demand paging and swap ok",
                         b"[verify] syscall copy into swapped heap ok",
                         b"[verify] indexed swap ok heap_pages=52 lookups_per_swapin=1"))
    if args.release:
        required = [b"[boot] arch: ", b"fork_test: child", b"fork_test: parent", b"fork_test: waitpid returned exit status 23"]
    if not args.release and args.arch == "riscv":
        required.append(b"[verify] VirtIO modern MMIO read write flush and bounds ok")
    if not args.release and args.arch == "arm" and args.policy == "rr":
        required.append(b"[verify] ARM timer preempted both CPU-bound users without syscall")
    if args.dcache:
        required.append(b"[vm] ARM data cache opt-in enabled")
    if args.fpga_mock:
        required.extend((b"[verify] FPGA GPIO mock register masking", b"[verify] user read /dev/fpga0"))
    if args.trace:
        required.extend((b"[verify] block benchmark", b"trace: nominal_counter_hz=", b"trace: event"))
    if args.dma_mock:
        required.extend((b"[verify] FPGA DMA mock bounce buffers", b"[verify] user DMA loopback via devfs ok"))
    cursor = 0
    stage = 0
    failure = "timed out"
    errors = re.compile(rb"FAILED|\[panic\][^\n]*\n|PANIC|\[sync\] order error|\[vm\] selftest: .+|mkdir: failed|cat: cannot open|fork_test: failed")
    try:
        with selectors.DefaultSelector() as sel:
            sel.register(proc.stdout, selectors.EVENT_READ)
            while time.monotonic() < deadline:
                if not sel.select(max(0, deadline - time.monotonic())):
                    break
                chunk = os.read(proc.stdout.fileno(), 8192)
                if not chunk:
                    failure = f"QEMU exited before completing verification ({proc.wait()})"
                    break
                transcript.extend(chunk)
                if len(transcript) > 1_000_000:
                    failure = "unexpectedly large serial output"
                    break
                bad = errors.search(transcript)
                if bad:
                    failure = f"kernel failure: {bad.group().decode(errors='replace').strip()}"
                    break
                if args.release and b"[verify]" in transcript:
                    failure = "verify-only log in release image"
                    break
                if stage < len(stages):
                    expected, next_command = stages[stage]
                    found = transcript.find(expected, cursor)
                    if found >= 0:
                        if stage == 0:
                            shell_ms = (time.monotonic() - started) * 1000
                        cursor = found + len(expected)
                        stage += 1
                        if next_command:
                            proc.stdin.write(next_command)
                            proc.stdin.flush()
                if stage == len(stages) and all(marker in transcript for marker in required):
                    for line in transcript.splitlines():
                        if line.startswith((b"[verify] lifecycle", b"[verify] scheduler", b"[verify] semaphore", b"[verify] indexed swap", b"[verify] block benchmark", b"trace: ", b"stress: ")):
                            print(line.decode(errors="replace"))
                    print(f"boot_to_shell_ms={shell_ms:.3f}")
                    suite = "normal boot and shell" if args.release else "boot, PMM/VM, block IO, synchronization and shell"
                    print(f"PASS: {args.arch} {suite}")
                    return 0
        print(f"FAIL: {args.arch}: {failure}; shell steps={stage}/{len(stages)}", file=sys.stderr)
        print(transcript[-3000:].decode(errors="replace"), file=sys.stderr)
        for marker in required:
            if marker not in transcript:
                print(f"missing: {marker.decode()}", file=sys.stderr)
        return 1
    finally:
        args.log.parent.mkdir(parents=True, exist_ok=True)
        args.log.write_bytes(transcript)
        if proc.poll() is None:
            proc.terminate()
        try:
            proc.wait(timeout=3)
        except subprocess.TimeoutExpired:
            proc.kill()
            proc.wait()
        proc.stdin.close()
        proc.stdout.close()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--arch", required=True, choices=("riscv", "arm"))
    parser.add_argument("--log", type=Path, required=True)
    parser.add_argument("--trace", action="store_true")
    parser.add_argument("--dma-mock", action="store_true")
    parser.add_argument("--fpga-mock", action="store_true")
    parser.add_argument("--dcache", action="store_true")
    parser.add_argument("--policy", default="rr")
    parser.add_argument("--release", action="store_true", help="Smoke-test a normal boot without verification fixtures")
    parser.add_argument("--timeout", type=float, default=45)
    parser.add_argument("command", nargs=argparse.REMAINDER)
    args = parser.parse_args()
    try:
        if args.arch != "riscv" or args.release:
            return verify(args)
        # Never write to a user-provided image in Verify mode. The only
        # accepted block device for this fixture is an isolated temporary
        # image; the kernel refuses multiple VirtIO block devices.
        with tempfile.TemporaryDirectory(prefix="mono-virtio-") as directory:
            disk = Path(directory) / "fixture.img"
            with disk.open("wb") as f:
                size = 2 * 1024 * 1024
                f.truncate(size)
                f.seek(size - 4096)
                f.write(b"MONO-QEMU-SCRATCH-v1")
            args.command.extend([
                "-snapshot", "-global", "virtio-mmio.force-legacy=false",
                "-drive", f"if=none,id=fixture,file={disk},format=raw,cache=writeback",
                "-device", "virtio-blk-device,drive=fixture",
            ])
            return verify(args)
    except OSError as exc:
        parser.exit(1, f"FAIL: unable to run QEMU: {exc}\n")


if __name__ == "__main__":
    sys.exit(main())
