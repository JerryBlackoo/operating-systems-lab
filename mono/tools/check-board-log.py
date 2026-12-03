#!/usr/bin/env python3
"""Check a captured Z7-Lite serial log against the validation-image contract."""
import argparse
from pathlib import Path
import re


def check(log, revision, *, fpga=False, dcache=False, sd=False):
    log = log.replace("\r", "")
    if not re.fullmatch(r"[0-9a-f]{12}", revision):
        return ["expected a 12-character Git revision"]
    launch = log.lower().find("starting application at 0x00100020")
    if launch < 0 or not re.search(r"(?m)^U-Boot\s", log[:launch]):
        return ["missing U-Boot start/launch evidence"]
    log = log[launch:]
    expected = (
        "[boot] arch: armv7-a",
        "[verify] mapping ownership and rollback ok",
        "[verify] lifecycle rollback ok exec=",
        "[sync] prodcons ok count=1000",
        "[verify] semaphore FIFO and handoff ok rounds=4",
        "[verify] scheduler worker-a dispatches=",
        "[verify] scheduler worker-b dispatches=",
    )
    problems = [f"missing: {item}" for item in expected if item not in log]
    revisions = re.findall(r"(?m)^\[verify\] revision=([^\n]+)$", log)
    if revisions != [revision]:
        problems.append("the log does not have exactly one matching revision")
    shell = log.find("sh> ")
    if shell < 0:
        problems.append("user shell never started")
    else:
        for item in ("commands: help ps cat echo fork_test mkdir exit",
                     "Welcome to operating-systems-lab",
                     "mkdir: ok", "fork_test: parent", "fork_test: child"):
            if item not in log[shell:]:
                problems.append(f"missing shell response: {item}")
    if fpga:
        pairs = re.findall(r"(?m)^gpio: data=(\d+) irq_events=(\d+)$", log)
        if not any(int(b[1]) > int(a[1]) and b[0] != a[0] for a, b in zip(pairs, pairs[1:])):
            problems.append("no observed GPIO input transition with rising IRQ count")
        if "dma_test: six loopback lengths passed" not in log:
            problems.append("missing DMA loopback result")
    if dcache and "[vm] ARM data cache opt-in enabled" not in log:
        problems.append("D-cache-enabled boot marker missing")
    if sd and ("[sdhci] initialized Zynq SD0 (PIO)" not in log or
               "[fs] mounted existing OSFS v2" not in log or "sync: ok" not in log):
        problems.append("SD root mount and sync evidence missing")
    if re.search(r"FAILED|\[panic\]|PANIC|\[sync\] order error|fork_test: failed|mkdir: failed", log):
        problems.append("failure in kernel/shell output")
    return problems


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("serial_log", type=Path)
    parser.add_argument("--revision", required=True, help="exact 12-character Git revision")
    parser.add_argument("--fpga", action="store_true", help="require GPIO transitions and DMA loopback")
    parser.add_argument("--dcache", action="store_true", help="require the opt-in ARM cache marker")
    parser.add_argument("--sd", action="store_true", help="require SD root mount and sync markers")
    args = parser.parse_args()
    try:
        issues = check(args.serial_log.read_text(errors="replace"), args.revision, fpga=args.fpga, dcache=args.dcache, sd=args.sd)
    except OSError as exc:
        parser.exit(1, f"FAIL: {exc}\n")
    if issues:
        parser.exit(1, "FAIL:\n  " + "\n  ".join(issues) + "\n")
    print("PASS: supplied Z7-Lite serial log satisfies the validation contract")


if __name__ == "__main__":
    main()
