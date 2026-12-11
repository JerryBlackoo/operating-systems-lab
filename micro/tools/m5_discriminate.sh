#!/usr/bin/env bash
# M5 判别：改 motd 哈希必变；200KiB largefile 全量哈希与宿主一致。
#
# 镜像纪律：本脚本**不**碰 build/micro-root.img（那是用户的根镜像，
# `make run` / `make check` 都按只读方式使用它）。所有判别用镜像都生成在
# 脚本自有的临时目录里，跑完即删：
#   - 默认镜像：$WORK/default.img（内容与仓库默认镜像等价）
#   - 替代镜像：$WORK/alt.img（自定义 /motd）
# 这样反复跑判别脚本不会把用户手写的 /motd 覆盖回默认内容。
set -euo pipefail

MICRO="$(cd "$(dirname "$0")/.." && pwd)"
REPO="$(cd "$MICRO/.." && pwd)"
BUILD="$MICRO/build"
KERNEL="$BUILD/riscv/kernel.elf"
INITRD="$BUILD/user/initrd.img"
QEMU="${QEMU:-qemu-system-riscv64}"

WORK="$(mktemp -d "${TMPDIR:-/tmp}/m5-discriminate.XXXXXXXX")"
cleanup() { rm -rf "$WORK"; }
trap cleanup EXIT

DEFAULT_IMG="$WORK/default.img"
ALT_IMG="$WORK/alt.img"

DEFAULT_MOTD_SHA="74bf28d9c7030ae2deecf3cd87c9ba7580a5cc4b152070d3b1492671bc526e18"
LARGE_SHA="d60c9f8a016b8f4ac40ce4dc1813fc70f6bfa21cf47be8bc26ce612413bac594"

log() { printf '%s\n' "$*"; }

# 每个镜像用独立的 run 文件，避免两次 run 之间互相覆盖。
run_qemu_grep() {
    local image="$1"
    local pattern="$2"
    local run="$image.run"
    cp -f "$image" "$run"
    timeout 55s "$QEMU" -machine virt -m 128M -smp 1 -nographic -monitor none \
        -bios default \
        -drive "file=$run,if=none,format=raw,readonly=on,id=d0" \
        -device virtio-blk-device,drive=d0 \
        -initrd "$INITRD" -kernel "$KERNEL" 2>&1 \
        | strings | rg -e "$pattern" || true
}

log "[m5] build kernel + initrd + discriminate images (in $WORK)"
# 默认目标构建 kernel.elf；显式补 user/initrd，但不碰 $(FS_IMAGE)。
make -s -C "$MICRO" BOOT_MODULES=capability user initrd >/dev/null
python3 "$MICRO/tools/mkext4image.py" "$DEFAULT_IMG" >/dev/null
log "[m5] generated $DEFAULT_IMG ($(stat -c%s "$DEFAULT_IMG") bytes)"

log "[m5] qemu default motd + largefile hashes"
boot="$(run_qemu_grep "$DEFAULT_IMG" 'largefile|motd sha256=|\[block\] busy discriminate')"
echo "$boot" | tee "$WORK/m5-boot-default.txt"
echo "$boot" | rg -q "\[fs\] motd sha256=$DEFAULT_MOTD_SHA" || {
    log "[m5] FAIL default motd sha256"
    exit 1
}
echo "$boot" | rg -q "\[fs\] largefile sha256=$LARGE_SHA" || {
    log "[m5] FAIL largefile sha256 (expected full 200KiB)"
    exit 1
}
echo "$boot" | rg -q '\[ext4\] read /largefile: 204800 bytes' || {
    log "[m5] FAIL largefile byte count"
    exit 1
}
echo "$boot" | rg -q '\[block\] busy discriminate ok' || {
    log "[m5] FAIL block busy discriminate"
    exit 1
}

log "[m5] alternate motd image"
ALT_MOTD_FILE="$WORK/alt-motd.txt"
printf 'microkernel motd v2-changed\n' >"$ALT_MOTD_FILE"
python3 "$MICRO/tools/mkext4image.py" "$ALT_IMG" "$ALT_MOTD_FILE" >/dev/null
alt_sha="$(python3 -c "import hashlib; print(hashlib.sha256(b'microkernel motd v2-changed\n').hexdigest())")"
alt_boot="$(run_qemu_grep "$ALT_IMG" '\[fs\] motd sha256=')"
echo "$alt_boot"
echo "$alt_boot" | rg -q "sha256=$alt_sha" || {
    log "[m5] FAIL alternate motd sha256"
    exit 1
}
if echo "$alt_boot" | rg -q "sha256=$DEFAULT_MOTD_SHA"; then
    log "[m5] FAIL motd hash unchanged after image rewrite"
    exit 1
fi

log "[m5] PASS"
