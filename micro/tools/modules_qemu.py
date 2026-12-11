#!/usr/bin/env python3
"""逐模块在 QEMU 中单独启动，判定 PASS。

判定规则（与目标一致）：
  - 单模块镜像：必须打印 `<module>: all tests passed` 或 `[<module>] PASS`，
    且 QEMU 应自行退出（rc=0）。
  - capability 是**常驻镜像**：它跑完 demo 后进入 idle 心跳，不会自行关机。
    对它的正确判定是「出现 PASS 且之后没有 panic/fail」，QEMU 由外层 timeout
    结束是预期行为，不算失败。

用法：python3 tools/modules_qemu.py [--list]
"""
import os
import re
import selectors
import subprocess
import sys
import time
from pathlib import Path

# 以本文件位置推导根目录，不硬编码绝对路径：这样在临时快照、别的 checkout
# 或 CI 里跑 `make check` 时，测的一定是当前树的构建产物，而不是另一份树里
# 遗留的 kernel.elf / 根镜像。
ROOT = Path(__file__).resolve().parent.parent
os.chdir(ROOT)

# 常驻镜像：跑完不自退，靠 timeout 收尾。
RESIDENT = {"capability"}


def modules():
    """
    读取模块清单。

    必须用 --no-print-directory：否则顶层 make 会先打印
    "make: Entering directory '...'"，按空白切分就会把它当成模块名，
    随后那些「模块」当然全都起不来，整个 check 变成假失败。
    命令本身失败时返回 None（而不是空列表），让调用方明确报错 ——
    空清单曾经让本脚本直接打印 ALL MODULES PASS 并退出 0。
    """
    out = subprocess.run(["make", "-s", "--no-print-directory", "list-modules"],
                         cwd=ROOT, capture_output=True, text=True)
    if out.returncode != 0:
        print(f"[modules] make list-modules failed rc={out.returncode}: "
              f"{out.stderr.strip()[:200]}", file=sys.stderr)
        return None
    names = []
    for line in out.stdout.splitlines():
        line = line.strip()
        if not line or line.startswith("make"):
            continue
        names.extend(line.split())
    if not names:
        print("[modules] make list-modules produced no module names",
              file=sys.stderr)
        return None
    return names


def _reap(proc):
    """
    结束一个仍在运行的子进程，失败也不抛异常。

    terminate()/kill() 都会抛 PermissionError：沙箱、缺 CAP_KILL 的容器、
    或进程已被回收（ProcessLookupError）都会命中。这些情况下崩溃会让整个
    验收以 traceback 收场，掩盖真正的模块判定结果——和「模块清单读空却
    打印 ALL MODULES PASS」是同一类误报。

    返回 True 表示确认进程已不在运行。
    """
    for sig in ("terminate", "kill"):
        if proc.poll() is not None:
            return True
        try:
            getattr(proc, sig)()
        except ProcessLookupError:
            return True          # 已经退出，正是我们要的结果
        except PermissionError:
            # 发不出信号：无法确认它停下来了。交给调用方标注，不崩溃。
            return proc.poll() is not None
        try:
            proc.wait(timeout=5)
            return True
        except subprocess.TimeoutExpired:
            continue
        except (ProcessLookupError, PermissionError):
            return proc.poll() is not None
    return proc.poll() is not None


def run_one(name, timeout=75):
    """
    跑一个模块镜像。

    - 常驻镜像（capability）不会自行退出：一旦看到 PASS 就可以提前杀掉 QEMU，
      不必等满 timeout。
    - 非驻留模块必须**同时**满足「出现 PASS 标记」和「进程自行正常退出（rc=0）」。
      只看 PASS 会让「打印 PASS 后崩溃/超时被杀」的子进程误判为通过。
    - 读取用 selector + 短超时，而不是阻塞 stdout.read()：静默子进程会让
      阻塞读一直等到管道关闭，deadline 形同虚设。
    """
    resident = name in RESIDENT
    proc = subprocess.Popen(
        ["make", "-s", "run", f"BOOT_MODULES={name}"],
        cwd=ROOT, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    buf = bytearray()
    deadline = time.time() + timeout
    ok = False
    timed_out = False
    pass_re = re.compile(
        rf"(\[{re.escape(name)}\] PASS|{re.escape(name)}: all tests passed|"
        rf"\[bootstrap\] PASS|demo: all tests passed)".encode())

    fd = proc.stdout.fileno()
    sel = selectors.DefaultSelector()
    sel.register(fd, selectors.EVENT_READ)

    try:
        while True:
            remaining = deadline - time.time()
            if remaining <= 0:
                timed_out = True
                break
            if proc.poll() is not None:
                # 进程已退出：把管道里剩余数据读干净（非阻塞）。
                while True:
                    ready = sel.select(timeout=0)
                    if not ready:
                        break
                    try:
                        rest = os.read(fd, 65536)
                    except OSError:
                        rest = b""
                    if not rest:
                        break
                    buf.extend(rest)
                break
            events = sel.select(timeout=min(remaining, 0.2))
            if not events:
                continue
            try:
                chunk = os.read(fd, 4096)
            except OSError:
                chunk = b""
            if not chunk:
                time.sleep(0.02)
                continue
            buf.extend(chunk)
            if pass_re.search(bytes(buf)):
                ok = True
                if resident:
                    break
    finally:
        sel.close()

    rc = proc.poll()
    leftover = False
    self_exited = True      # 进程是否在被我们收尾前就已经自己退出
    if not _reap(proc):
        # 信号发不出去：这台机器上我们没法收尾。判定照常给出，但要显式
        # 告知进程可能仍在运行，不能假装已经清理干净。
        leftover = True
        print(f"  note {name:12} could not stop qemu (no signal permission); "
              f"it may still be running", file=sys.stderr)
        rc = None
        self_exited = False
    else:
        rc = proc.poll()
        if rc is not None and rc < 0:
            # 被我们（或外层 timeout）终止：不算自行退出。
            self_exited = False

    text = bytes(buf).decode("utf-8", "replace")
    if pass_re.search(bytes(buf)):
        ok = True
    # 只把明确的失败信号当失败；"FAIL" 在 demo 脚本里也用于负向用例，
    # 这里只查内核/模型自己打印的断言失败与 panic。
    bad = re.search(r"(demo_fail|Assertion|panic|: FAIL|FAIL at line)", text)
    return (name, rc, ok, (bad.group(0) if bad else ""), leftover, timed_out,
            self_exited)


def main():
    modlist = modules()
    if "--list" in sys.argv:
        if not modlist:
            return 1
        print("\n".join(modlist))
        return 0

    if not modlist:
        print("\nFAIL: could not read module list from make list-modules")
        return 1

    fails = []
    leftover = []
    for name in modlist:
        n, rc, ok, bad, unsignaled, timed_out, self_exited = run_one(name)
        resident = n in RESIDENT
        # 判定规则：
        #   - 常驻镜像（capability）：只要出现 PASS 且无 panic/fail 即通过。
        #     QEMU 由本脚本或外层 timeout 收尾（rc 可能是 -9 / 124），属预期。
        #   - 非驻留：必须出现 PASS **且进程自行以 0 退出**。这样「打印
        #     PASS 后崩溃」或「跑飞被 timeout 杀掉」都不会被误判为通过。
        if resident:
            verdict = "ok" if (ok and not bad) else "FAIL"
        else:
            verdict = "ok" if (ok and not bad and self_exited and rc == 0) else "FAIL"
        if verdict == "FAIL":
            fails.append((n, rc, ok, bad, timed_out, self_exited))
        if unsignaled:
            leftover.append(n)
        note = ""
        if timed_out:
            note = " (timed out)"
        elif not resident and ok and not self_exited:
            note = f" (PASS 但未自行退出 rc={rc})"
        elif not resident and ok and rc not in (0, None):
            note = f" (PASS 但退出码 {rc})"
        print(f"  {verdict:4} {n:12} rc={str(rc):5} pass={ok} "
              f"{('bad=' + bad) if bad else ''}{note}")

    if fails:
        print(f"\nFAILURES: {fails}")
        return 1
    if leftover:
        # 判定本身有效，但这台机器没能收尾；不能报「全绿」蒙过去。
        print(f"\nINCONCLUSIVE: module PASS verdicts ok, but qemu could not be "
              f"stopped for: {', '.join(leftover)}")
        print("  (no permission to signal child processes; check may leave "
              "stray qemu instances behind)")
        return 2
    print("\nALL MODULES PASS")
    return 0


if __name__ == "__main__":
    sys.exit(main())
