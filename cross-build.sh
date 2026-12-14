#!/bin/bash
# cross-build.sh - 交叉编译 dpm（含 GTK3 GUI）到目标架构
# 用法: ./cross-build.sh <arch> [output]
#   arch: arm64 | armhf
set -euo pipefail

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
ARCH="$1"
OUT="${2:-$ROOT/dpm}"

case "$ARCH" in
    arm64) T=aarch64-linux-gnu ;;
    armhf) T=arm-linux-gnueabihf ;;
    *) echo "usage: $0 <arm64|armhf> [output]" >&2; exit 2 ;;
esac

SYSROOT="/opt/dpm-sysroot/$ARCH"
[ -d "$SYSROOT/usr/include" ] || { echo "缺少 sysroot: $SYSROOT，请先运行 prepare-sysroot.sh $ARCH" >&2; exit 3; }
command -v "$T-gcc" >/dev/null 2>&1 || { echo "缺少编译器 $T-gcc" >&2; exit 3; }

# --- pkg-config：只读目标架构 .pc，输出 /usr/... 相对路径 ---
export PKG_CONFIG_LIBDIR="$SYSROOT/usr/lib/$T/pkgconfig:$SYSROOT/usr/share/pkgconfig"
unset PKG_CONFIG_SYSROOT_DIR

# 把 -I/usr/... / -L/usr/... 转成绝对 sysroot 路径（--sysroot 不会重写 -I/-L）
# 先按空格拆成多行，再逐行转换，保证每个 flag 独立成元素
to_abs() { printf '%s\n' "$1" | tr ' ' '\n' | sed -e "s|-I/|-I$SYSROOT/|g" -e "s|-L/|-L$SYSROOT/|g"; }

GTK_INC_RAW=$(pkg-config --cflags-only-I gtk+-3.0 2>/dev/null || true)
GTK_LIB_RAW=$(pkg-config --libs gtk+-3.0 2>/dev/null || true)

# 用数组承载参数，避免词拆分丢失
INC_FLAGS=()
while IFS= read -r tok; do [ -n "$tok" ] && INC_FLAGS+=("$tok"); done < <(to_abs "$GTK_INC_RAW")
LIB_FLAGS=()
while IFS= read -r tok; do [ -n "$tok" ] && LIB_FLAGS+=("$tok"); done < <(to_abs "$GTK_LIB_RAW")
echo "  INC 参数数: ${#INC_FLAGS[@]}, LIB 参数数: ${#LIB_FLAGS[@]}"

SRC="src/util.c src/http.c src/deps.c src/packages.c src/dpkg.c src/solver.c src/deb.c src/sources.c src/repo.c src/commands.c src/state.c src/gui.c src/ratings.c src/main.c"

cd "$ROOT"
echo "==> 交叉编译 $ARCH (GTK GUI): $T-gcc"
# --sysroot 重定向链接脚本中的绝对路径(如 /lib/$T/libm.so.6)；
# -I/-L 用绝对路径，故不受 --sysroot 重写影响，二者可共存。
$T-gcc -std=gnu11 -O2 --sysroot="$SYSROOT" \
    "${INC_FLAGS[@]}" \
    -DWITH_GUI=1 \
    -o "$OUT" \
    $SRC \
    -L"$SYSROOT/lib/$T" -L"$SYSROOT/lib" \
    -lcurl -lcrypto -larchive -lm \
    "${LIB_FLAGS[@]}"

echo "OK: $OUT"
file "$OUT"
