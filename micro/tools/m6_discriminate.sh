#!/usr/bin/env bash
# M6 判别：两进程同一 VA 落到不同 frame；越权写被 VM 明确拒绝。
#
# 镜像纪律：不重建、不复用 build/micro-root.img。判别所需镜像生成在脚本
# 自有的临时目录里，跑完即删；kernel/initrd 仍用当前树的构建产物（只读）。
set -euo pipefail

MICRO="$(cd "$(dirname "$0")/.." && pwd)"
BUILD="$MICRO/build"
QEMU="${QEMU:-qemu-system-riscv64}"

WORK="$(mktemp -d "${TMPDIR:-/tmp}/m6-discriminate.XXXXXXXX")"
cleanup() { rm -rf "$WORK"; }
trap cleanup EXIT

ROOT_IMG="$WORK/root.img"
RUN_IMG="$WORK/root-run.img"
LOG="$WORK/m6.log"

mkdir -p "$MICRO/.artifacts"

make -s -C "$MICRO" BOOT_MODULES=capability user initrd >/dev/null
python3 "$MICRO/tools/mkext4image.py" "$ROOT_IMG" >/dev/null
cp -f "$ROOT_IMG" "$RUN_IMG"

log="$(timeout 55s "$QEMU" -machine virt -m 128M -smp 1 -nographic -monitor none \
    -bios default \
    -drive "file=$RUN_IMG,if=none,format=raw,readonly=on,id=d0" \
    -device virtio-blk-device,drive=d0 \
    -initrd "$BUILD/user/initrd.img" \
    -kernel "$BUILD/riscv/kernel.elf" 2>&1 | strings || true)"
printf '%s\n' "$log" > "$LOG"

fail() {
    echo "[m6] FAIL $*"
    exit 1
}

echo "$log" | rg -q '\[vm\] serving in U-mode as=[0-9a-f]+' ||
    fail "VM not serving in U-mode"
echo "$log" | rg -q '\[vm\] reserve tid=[0-9]+ va=0000000040020000 len=4096 ok' ||
    fail "missing explicit reserve"
echo "$log" | rg -q '\[fault\] resumed' ||
    fail "missing resumed"

echo "$log" | rg '\[vm\] map tid=' | tee "$WORK/m6-vm-maps.txt" || true
count="$(echo "$log" | rg -c '\[heaptest(2)?\] store ok' || true)"
lines="$(echo "$log" | rg -c '\[vm\] map tid=' || true)"
if [ "${count:-0}" -lt 2 ]; then
    fail "expected 2x heaptest store ok got ${count:-0}"
fi
if [ "${lines:-0}" -lt 2 ]; then
    fail "expected >=2 map lines got ${lines:-0}"
fi

va1="$(rg -o 'va=[0-9a-f]+' "$WORK/m6-vm-maps.txt" | head -1)"
va2="$(rg -o 'va=[0-9a-f]+' "$WORK/m6-vm-maps.txt" | tail -1)"
f1="$(rg -o 'frame=[0-9a-f]+' "$WORK/m6-vm-maps.txt" | head -1)"
f2="$(rg -o 'frame=[0-9a-f]+' "$WORK/m6-vm-maps.txt" | tail -1)"

[ "$va1" = "$va2" ] || fail "va mismatch $va1 vs $va2"
[ "$f1" != "$f2" ] || fail "same frame for two processes $f1"
echo "$log" | rg -q '\[fault\] rejected tid=[0-9]+ status=-4' ||
    fail "missing explicit deny"
echo "$log" | rg -q '\[vm\] deny tid=[0-9]+ va=0000000050000000 reason=rights' ||
    fail "missing VM rights denial"
if echo "$log" | rg -q 'unexpected trap|\[panic\]'; then
    fail "kernel fell into trap/panic"
fi

# 归档日志到 .artifacts，便于事后回溯（临时目录会被清掉）。
ARCHIVE="$MICRO/.artifacts/m6-discriminate-$(date +%Y%m%d-%H%M%S).log"
cp -f "$LOG" "$ARCHIVE"

echo "[m6] PASS same_va=$va1 frames $f1 vs $f2 (deny status=-4, log=$ARCHIVE)"
