#!/bin/sh
# dpm C port - 真正的多架构构建脚本
# 支持本机构建与交叉编译：arm64 / amd64 / armhf / all
set -eu

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
VERSION=${VERSION:-0.2.0}
WITH_GUI=${WITH_GUI:-1}
OUTPUT="$ROOT/dist"

NATIVE_ARCH=$(dpkg --print-architecture 2>/dev/null || echo amd64)

# triplet / gcc / pkgconfig 前缀映射
arch_cc() {
    case "$1" in
        amd64) echo "${CC:-gcc}" ;;
        arm64) echo "aarch64-linux-gnu-gcc" ;;
        armhf) echo "arm-linux-gnueabihf-gcc" ;;
    esac
}
arch_triplet() {
    case "$1" in
        amd64) echo "x86_64-linux-gnu" ;;
        arm64) echo "aarch64-linux-gnu" ;;
        armhf) echo "arm-linux-gnueabihf" ;;
    esac
}

build_one() {
    ARCH="$1"
    case "$ARCH" in
        arm64|amd64|armhf) ;;
        *) echo "Unsupported architecture: $ARCH" >&2; return 2 ;;
    esac
    case "$VERSION" in
        *[!0-9A-Za-z.+:~-]*|'') echo "Invalid Debian version: $VERSION" >&2; return 2 ;;
    esac

    STAGE="$ROOT/.package-root-$ARCH"
    CC_BIN=$(arch_cc "$ARCH")
    TRIPLET=$(arch_triplet "$ARCH")

    if ! command -v "$CC_BIN" >/dev/null 2>&1; then
        echo "ERROR: 缺少交叉编译器 $CC_BIN（目标 $ARCH）。" >&2
        echo "       安装: sudo apt install gcc-$TRIPLET" >&2
        return 3
    fi

    echo "==> 构建 $ARCH (编译器 $CC_BIN, GUI=$WITH_GUI) ..."
    rm -rf "$STAGE"
    mkdir -p "$OUTPUT" "$STAGE/DEBIAN" "$STAGE/etc/dpm/sources.list.d" \
             "$STAGE/usr/bin" "$STAGE/usr/share/doc/dpm" \
             "$STAGE/usr/share/doc/dpm/examples" \
             "$STAGE/usr/share/dpm/locale/zh_CN/LC_MESSAGES" \
             "$STAGE/usr/share/dpm/locale/en/LC_MESSAGES"

    cd "$ROOT"
    if [ "$ARCH" = "$NATIVE_ARCH" ]; then
        make clean >/dev/null 2>&1 || true
        make GUI="$WITH_GUI" >/dev/null
        BIN="$ROOT/dpm"
    else
        # 真正的交叉编译：准备目标架构 sysroot（含 GTK3），用 cross-build.sh 编译
        SYSROOT="/opt/dpm-sysroot/$ARCH"
        if [ ! -e "$SYSROOT/usr/include/gtk-3.0/gtk/gtk.h" ]; then
            echo "  首次构建 $ARCH，准备含 GTK3 的 sysroot ..."
            "$ROOT/prepare-sysroot.sh" "$ARCH"
        fi
        "$ROOT/cross-build.sh" "$ARCH" "$ROOT/dpm.cross"
        BIN="$ROOT/dpm.cross"
    fi

    # 校验产物架构，杜绝"用本机 gcc 编译却打目标架构标签"
    BIN_ARCH=$(dpkg-architecture -qDEB_HOST_ARCH 2>/dev/null || echo "$ARCH")
    FILE_OUT=$(file -b "$BIN" 2>/dev/null || true)
    case "$ARCH" in
        arm64) case "$FILE_OUT" in *aarch64*|*ARM\ aarch64*) ;; *) echo "ERROR: 产物不是 arm64: $FILE_OUT" >&2; return 4 ;; esac ;;
        armhf) case "$FILE_OUT" in *ARM*|*arm*) ;; *) echo "ERROR: 产物不是 armhf: $FILE_OUT" >&2; return 4 ;; esac ;;
        amd64) case "$FILE_OUT" in *x86-64*|*x86_64*) ;; *) echo "ERROR: 产物不是 amd64: $FILE_OUT" >&2; return 4 ;; esac ;;
    esac

    install -m 0755 "$BIN" "$STAGE/usr/bin/dpm"
    install -m 0644 README.md "$STAGE/usr/share/doc/dpm/README.md"
    install -m 0644 tuna.list "$STAGE/usr/share/doc/dpm/examples/tuna.list"
    install -m 0644 repo.list "$STAGE/usr/share/doc/dpm/examples/repo.list"
    install -m 0644 no-purge.list "$STAGE/etc/dpm/no-purge.list"
    # 桌面启动器与图标（应用菜单里可见 "dpm 软件商店"）
    install -d "$STAGE/usr/share/applications"
    install -m 0644 dpm.desktop "$STAGE/usr/share/applications/dpm.desktop"
    install -d "$STAGE/usr/share/icons/hicolor/scalable/apps"
    install -m 0644 dpm.svg "$STAGE/usr/share/icons/hicolor/scalable/apps/dpm.svg"
    # PolicyKit action：pkexec 提权弹窗显示 dpm 图标与说明（auth_admin_keep 缓存 5 分钟）
    install -d "$STAGE/usr/share/polkit-1/actions"
    install -m 0644 com.github.zizhao-7891.dpm.policy \
        "$STAGE/usr/share/polkit-1/actions/com.github.zizhao-7891.dpm.policy"
    # 安装后按发行版生成软件源（init-sources）并自动选最快源的维护脚本
    install -m 0755 postinst "$STAGE/DEBIAN/postinst"

    python3 - "$ROOT/po/dpm.zh_CN.po" "$STAGE/usr/share/dpm/locale/zh_CN/LC_MESSAGES/dpm.mo" \
        "$ROOT/po/dpm.en.po" "$STAGE/usr/share/dpm/locale/en/LC_MESSAGES/dpm.mo" <<'PY'
import ast, struct, sys
def parse(path):
    messages = {}; msgid = msgstr = section = None
    def finish():
        nonlocal msgid, msgstr
        if msgid is not None and msgstr: messages[msgid] = msgstr
    for raw in open(path, encoding="utf-8"):
        line = raw.rstrip("\n")
        if line.startswith("#") or not line: continue
        if line.startswith("msgid "):
            finish(); msgid = ast.literal_eval(line[6:].strip()); msgstr = None; section = "id"
        elif line.startswith("msgstr "):
            msgstr = ast.literal_eval(line[7:].strip()); section = "str"
        elif line.startswith('"') and section:
            v = ast.literal_eval(line.strip())
            if section == "id": msgid += v
            else: msgstr = (msgstr or "") + v
    finish(); return messages
def write_mo(messages, path):
    ids = sorted(messages); strs = [messages[k] for k in ids]
    ids_b = [k.encode("utf-8") for k in ids]; strs_b = [v.encode("utf-8") for v in strs]
    n = len(ids); ot = 28; tt = ot + n*8; doff = tt + n*8
    od = b""; oo = []
    for v in ids_b: oo.append((len(v), doff+len(od))); od += v + b"\0"
    td = b""; to = []
    for v in strs_b: to.append((len(v), doff+len(od)+len(td))); td += v + b"\0"
    out = struct.pack("<7I", 0x950412de, 0, n, ot, tt, 0, 0)
    for l, o in oo: out += struct.pack("<2I", l, o)
    for l, o in to: out += struct.pack("<2I", l, o)
    open(path, "wb").write(out + od + td)
for i in range(1, len(sys.argv), 2): write_mo(parse(sys.argv[i]), sys.argv[i+1])
PY
    chmod 0644 "$STAGE/usr/share/dpm/locale/zh_CN/LC_MESSAGES/dpm.mo" \
               "$STAGE/usr/share/dpm/locale/en/LC_MESSAGES/dpm.mo"
    find "$STAGE" -type d -exec chmod 0755 {} +

    GUI_DEP=""
    # breeze-gtk-theme：Breeze 外观（Debian/Ubuntu 通用包名），装包即得 Breeze 主题
    [ "$WITH_GUI" = "1" ] && GUI_DEP=", libgtk-3-0, breeze-gtk-theme"
    cat > "$STAGE/DEBIAN/control" <<EOF
Package: dpm
Version: $VERSION
Section: admin
Priority: optional
Architecture: $ARCH
Maintainer: dpm maintainers
Depends: libc6, dpkg, gpgv, libarchive13 | libarchive13t64, libcurl4, libssl3${GUI_DEP}
Recommends: policykit-1 | pkexec
Description: lightweight Debian package manager (C port + GTK GUI)
 A C port of dpm for signed Debian repositories with an optional GTK3 GUI.
EOF
    printf '%s\n' '/etc/dpm/no-purge.list' > "$STAGE/DEBIAN/conffiles"
    dpkg-deb --root-owner-group --build "$STAGE" "$OUTPUT/dpm_${VERSION}_${ARCH}.deb"
    echo "OK: $OUTPUT/dpm_${VERSION}_${ARCH}.deb  ($FILE_OUT)"
    rm -rf "$STAGE"
}

TARGET=${ARCH:-$NATIVE_ARCH}
if [ "$TARGET" = "all" ]; then
    for a in amd64 arm64 armhf; do
        build_one "$a" || { echo "构建 $a 失败，已停止。" >&2; exit 1; }
    done
else
    build_one "$TARGET"
fi
echo "全部完成。产物目录: $OUTPUT"
