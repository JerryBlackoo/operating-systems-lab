#!/usr/bin/env python3
"""Mount a fresh test-only image, exercise flush, reboot, and refuse invalid media."""
import argparse
import hashlib
import os
from pathlib import Path
import selectors
import struct
import subprocess
import sys
import tempfile
import time


def boot(command, disk, sequence, sd):
    if sd:
        args = command + ["-drive", f"if=sd,index=0,file={disk},format=raw,cache=writethrough"]
    else:
        args = command + ["-global", "virtio-mmio.force-legacy=false",
                      "-drive", f"if=none,id=root,file={disk},format=raw,cache=writeback",
                      "-device", "virtio-blk-device,drive=root"]
    transcript = b""
    cursor = 0
    deadline = time.monotonic() + 30
    with subprocess.Popen(args, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                          stderr=subprocess.STDOUT) as proc:
        try:
            with selectors.DefaultSelector() as sel:
                sel.register(proc.stdout, selectors.EVENT_READ)
                for expected, sending in sequence:
                    while (pos := transcript.find(expected, cursor)) < 0:
                        remaining = deadline - time.monotonic()
                        if remaining <= 0 or not sel.select(remaining):
                            raise RuntimeError(f"missing marker {expected!r}")
                        chunk = os.read(proc.stdout.fileno(), 8192)
                        if not chunk:
                            raise RuntimeError(f"QEMU exited before {expected!r}")
                        transcript += chunk
                        if b"[panic]" in transcript and not expected.startswith(b"OSFS mount refused"):
                            raise RuntimeError("kernel panic while testing persistent root")
                        if len(transcript) > 256_000:
                            raise RuntimeError("unexpected serial output rate")
                    cursor = pos + len(expected)
                    if sending:
                        proc.stdin.write(sending)
                        proc.stdin.flush()
        except Exception:
            sys.stderr.buffer.write(transcript[-4000:])
            raise
        finally:
            if proc.poll() is None:
                proc.terminate()
                try:
                    proc.wait(timeout=3)
                except subprocess.TimeoutExpired:
                    proc.kill()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--sd", action="store_true")
    parser.add_argument("command", nargs=argparse.REMAINDER)
    options = parser.parse_args()
    command = options.command
    if command[:1] == ["--"]:
        command = command[1:]
    with tempfile.TemporaryDirectory(prefix="mono-persist-") as temp:
        good = Path(temp) / "osfs.img"
        subprocess.run([sys.executable, "tools/mkfs.py", str(good)], check=True)
        # Model an interrupted create: a fully initialized unreachable inode
        # and leaked bitmap bits, no directory entry committed.
        with good.open("r+b") as f:
            f.seek(4096)
            f.write(bytes([0b1111]))
            f.seek(8192 + 20)
            f.write(bytes([1]))
            f.seek(3 * 4096 + 3 * 48)
            f.write(struct.pack("<HHI8IHHI", 1, 1, 0, *([0] * 8), 0o644, 0, 0))
        boot(command, good, [(b"reclaimed unreachable inodes=1", None),
                             (b"sh> ", b"write /persistent reboot-proof\n"),
                             (b"write: ok", b"sync\n"),
                             (b"sync: ok", None)], options.sd)
        boot(command, good, [(b"reclaimed unreachable inodes=0", None),
                             (b"sh> ", b"cat /persistent\n"),
                             (b"reboot-proof", None)], options.sd)
        bad = Path(temp) / "invalid.img"
        data = bytearray(good.read_bytes())
        data[0:4] = b"BAD!"
        bad.write_bytes(data)
        before = hashlib.sha256(data).digest()
        boot(command, bad, [(b"OSFS mount refused; disk was not formatted", None)], options.sd)
        if hashlib.sha256(bad.read_bytes()).digest() != before:
            raise RuntimeError("bad-superblock fixture was modified")
    print("PASS: persistent data after reboot, unreachable inode recovery, invalid image unchanged")


if __name__ == "__main__":
    main()
