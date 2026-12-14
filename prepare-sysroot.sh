#!/bin/bash
# prepare-sysroot.sh - 为目标架构准备交叉编译 sysroot
# 从 Ubuntu ports 镜像下载目标架构的库包并解包到 sysroot，不污染主机系统。
# 用法: ./prepare-sysroot.sh arm64 [armhf]
set -euo pipefail

# 多镜像列表：单个镜像可能限流/返回 403，下载失败时自动轮换。
MIRRORS=(
    "https://mirrors.aliyun.com/ubuntu-ports"
    "https://mirrors.ustc.edu.cn/ubuntu-ports"
    "https://mirrors.huaweicloud.com/ubuntu-ports"
    "https://mirrors.cloud.tencent.com/ubuntu-ports"
    "https://mirrors.tuna.tsinghua.edu.cn/ubuntu-ports"
)
SUITE="noble"
UA="Debian APT-HTTP/1.3"   # 部分镜像对默认 curl UA 有访问限制
WORK="/tmp/dpm-sysroot-build"

# 从任一镜像下载文件：轮换镜像直到某个成功。
# 用法: fetch_file <相对路径> <输出文件>
fetch_file() {
    local rel="$1" out="$2" m
    for m in "${MIRRORS[@]}"; do
        if curl -fsSL --max-time 120 -A "$UA" "$m/$rel" -o "$out" 2>/dev/null && [ -s "$out" ]; then
            return 0
        fi
    done
    return 1
}

triplet_for() {
    case "$1" in
        arm64) echo "aarch64-linux-gnu" ;;
        armhf) echo "arm-linux-gnueabihf" ;;
        *) echo "" ;;
    esac
}

# 下载并解压某架构的 Packages.gz 索引，合并到一个文本文件
fetch_index() {
    local arch="$1" out="$2"
    : > "$out"
    for comp in main universe; do
        for suite in "$SUITE" "${SUITE}-updates"; do
            local rel="dists/$suite/$comp/binary-$arch/Packages.gz"
            local tmp="$WORK/${arch}-${suite}-${comp}.gz"
            fetch_file "$rel" "$tmp" || continue
            gzip -dc "$tmp" >> "$out" 2>/dev/null || true
        done
    done
}

# 从合并索引中递归解析包及其依赖，输出 "Filename" 列表
resolve_packages() {
    local index="$1"; shift
    local wanted=("$@")
    local queue=() seen=() files=()

    for w in "${wanted[@]}"; do queue+=("$w"); done

    while [ ${#queue[@]} -gt 0 ]; do
        local cur="${queue[0]}"; queue=("${queue[@]:1}")
        # 跳过已处理
        local done=0
        for s in "${seen[@]}"; do [ "$s" = "$cur" ] && done=1; done
        [ $done -eq 1 ] && continue
        seen+=("$cur")

        # 解析该包的段落
        local record
        record=$(awk -v want="$cur" '
            BEGIN{RS="";FS="\n"}
            {
                pkg=""; fn=""; deps=""
                for(i=1;i<=NF;i++){
                    if($i ~ /^Package: /){pkg=substr($i,10)}
                    else if($i ~ /^Filename: /){fn=substr($i,11)}
                    else if($i ~ /^Depends: /){deps=substr($i,10)}
                    else if($i ~ /^Pre-Depends: /){deps=deps","substr($i,13)}
                }
                if(pkg==want){print "FN="fn; print "DEPS="deps; exit}
            }
        ' "$index")

        [ -z "$record" ] && { echo "WARN: 未找到包 $cur" >&2; continue; }

        local fn dep
        fn=$(echo "$record" | sed -n 's/^FN=//p')
        [ -n "$fn" ] && files+=("$fn")

        deps=$(echo "$record" | sed -n 's/^DEPS=//p')
        # 解析依赖名：按 , 分割，去掉版本约束与架构限定，跳过替代(|)与虚拟包
        IFS=',' read -ra dep_list <<< "$deps"
        for d in "${dep_list[@]}"; do
            d=$(echo "$d" | sed 's/|.*//; s/^[[:space:]]*//; s/[[:space:]]*$//')
            # 取第一个词作为包名，去掉 :any/:native 等
            dep=$(echo "$d" | awk '{print $1}' | sed 's/:.*//')
            case "$dep" in
                ""|libc-bin|dpkg|base-files) continue ;;
                *-dev|lib*|zlib*|libgcc*|libstdc*) queue+=("$dep") ;;
            esac
        done
    done

    printf '%s\n' "${files[@]}"
}

prepare() {
    local arch="$1"
    local triplet
    triplet=$(triplet_for "$arch")
    [ -z "$triplet" ] && { echo "不支持的架构: $arch" >&2; return 1; }

    local dlroot="/opt/dpm-sysroot/$arch-dl"    # 纯下载解包区
    local sysroot="/opt/dpm-sysroot/$arch"      # 最终可用 sysroot
    local compiler_root="/usr/$triplet"         # 编译器自带基础 sysroot
    local index="$WORK/${arch}-Packages.txt"
    echo "==> 准备 $arch sysroot ($sysroot)"

    mkdir -p "$WORK" "$dlroot"
    [ -s "$index" ] || fetch_index "$arch" "$index"
    echo "  索引: $(wc -l < "$index") 行"

    # 递归解析 curl + openssl + zlib + GTK3 + libarchive 及其依赖
    local files
    files=$(resolve_packages "$index" libcurl4-openssl-dev libssl-dev zlib1g-dev libgtk-3-dev libarchive-dev)

    local count=0 fail=0
    while IFS= read -r fn; do
        [ -z "$fn" ] && continue
        local pkgfile="$WORK/$(basename "$fn")"
        if [ ! -s "$pkgfile" ]; then
            # 轮换多个镜像下载，规避单镜像限流/403
            if ! fetch_file "$fn" "$pkgfile"; then
                echo "  WARN: 下载失败(已轮换所有镜像) $fn" >&2; rm -f "$pkgfile"; fail=$((fail+1)); continue;
            fi
        fi
        dpkg-deb -x "$pkgfile" "$dlroot"
        count=$((count+1))
    done <<< "$files"
    echo "  解包 $count 个包，失败 $fail 个"

    # ---- normalize: 以编译器 sysroot 为基底，合并下载的头/库 ----
    [ -d "$compiler_root" ] || { echo "缺少编译器 sysroot: $compiler_root" >&2; return 1; }
    rm -rf "$sysroot"
    cp -a "$compiler_root" "$sysroot"

    # 完整合并下载的 usr 目录树（保留 Debian 多架构目录结构）。
    # GTK3/glib 的架构特定头（如 usr/lib/<triplet>/glib-2.0/include/glibconfig.h）
    # 必须保持在原位，pkg-config 与头文件 #include 依赖此结构。
    mkdir -p "$sysroot/usr"
    [ -d "$dlroot/usr" ] && cp -a "$dlroot/usr/"* "$sysroot/usr/" 2>/dev/null || true

    # 合并下载的 lib 目录树（运行库的 .so.6 等）
    [ -d "$dlroot/lib" ] && cp -a "$dlroot/lib/"* "$sysroot/lib/" 2>/dev/null || true

    # 头文件：把架构特定 include 目录内容也合并到通用 include（兼容简单 -I 编译）
    mkdir -p "$sysroot/usr/include"
    [ -d "$sysroot/usr/include/$triplet" ] && \
        cp -a "$sysroot/usr/include/$triplet/"* "$sysroot/usr/include/" 2>/dev/null || true

    # 运行库：把 lib/<triplet> 的库镜像到 lib 顶层（链接脚本引用绝对路径 /lib/...）
    mkdir -p "$sysroot/lib/$triplet" "$sysroot/usr/lib/$triplet"
    cp -a "$dlroot/usr/lib/$triplet/"*.so "$dlroot/usr/lib/$triplet/"*.so.* "$dlroot/usr/lib/$triplet/"*.a "$sysroot/lib/" 2>/dev/null || true
    cp -a "$sysroot/lib/"*.so* "$sysroot/lib/$triplet/" 2>/dev/null || true
    cp -a "$sysroot/lib/libc_nonshared.a" "$sysroot/usr/lib/$triplet/" 2>/dev/null || true

    # pkgconfig：确保目标架构 .pc 文件在标准位置
    [ -d "$dlroot/usr/lib/$triplet/pkgconfig" ] && \
        cp -a "$dlroot/usr/lib/$triplet/pkgconfig" "$sysroot/usr/lib/$triplet/" 2>/dev/null || true

    # 生成 pkg-config 包装器：让 PKG_CONFIG_LIBDIR 指向目标架构 .pc，且裁剪 -I/-L 为 sysroot 相对
    mkdir -p "$sysroot/usr/bin"
    cat > "$sysroot/pkg-config-wrapper.sh" <<EOF
#!/bin/sh
# 交叉编译用 pkg-config：前缀 sysroot 到 -I/-L 路径
exec pkg-config --define-variable=prefix=/usr \\
    --define-variable=libdir=/usr/lib/$triplet \\
    "\$@"
EOF
    chmod +x "$sysroot/pkg-config-wrapper.sh"

    # 某些 .pc（如 gdk-pixbuf-2.0）Requires: shared-mime-info，但该系统包
    # 不提供 .pc 文件；补一个占位文件，避免 pkg-config 整体解析失败。
    mkdir -p "$sysroot/usr/share/pkgconfig"
    cat > "$sysroot/usr/share/pkgconfig/shared-mime-info.pc" <<'EOF'
prefix=/usr
Name: shared-mime-info
Description: placeholder for cross-compile
Version: 2.4
EOF

    echo "  完成: $sysroot (编译基底 $compiler_root)"
}

for a in "$@"; do prepare "$a"; done
