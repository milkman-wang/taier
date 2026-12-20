#!/bin/sh
# 把 dist/ 里的二进制打成 OpenWrt ipk（opkg 用；OpenWrt 25 起改用 apk，不适用）
# 用法：sh mkipk.sh            打全部架构
#       sh mkipk.sh aarch64_cortex-a53
set -e
cd "$(dirname "$0")"
VER=$(sed -n 's/^#define VERSION "\(.*\)"/\1/p' taier.c)-1
MAP="aarch64_cortex-a53:aarch64 aarch64_cortex-a72:aarch64 aarch64_cortex-a76:aarch64 aarch64_generic:aarch64 x86_64:x86_64
arm_cortex-a7_neon-vfpv4:armv7 mipsel_24kc:mipsel mipsel_24kc_24kf:mipsel mipsel_74kc:mipsel mips_24kc:mips riscv64_generic:riscv64"
export COPYFILE_DISABLE=1
TAR="tar --uid 0 --gid 0 --uname root --gname root --no-xattrs --format ustar"
mkdir -p ipk
for pair in $MAP; do
	arch=${pair%%:*}; bin=${pair#*:}
	[ $# -gt 0 ] && case " $* " in *" $arch "*) ;; *) continue ;; esac
	w=$(mktemp -d)
	mkdir -p "$w/data/usr/bin" "$w/ctrl"
	install -m 755 "dist/taier-$bin" "$w/data/usr/bin/taier"
	size=$(wc -c < "dist/taier-$bin" | tr -d ' ')
	cat > "$w/ctrl/control" <<CTL
Package: taier
Version: $VER
Source: taier
URL: https://github.com/milkman-wang/taier
Maintainer: milkman-wang
License: MIT
Section: net
Architecture: $arch
Installed-Size: $size
Description: 全球网测（GlobalSpeed）三网节点测速：识别本机线路，按官方推荐自动选点，静态单文件
CTL
	echo "2.0" > "$w/debian-binary"
	(cd "$w/ctrl" && $TAR -czf ../control.tar.gz ./control)
	(cd "$w/data" && $TAR -czf ../data.tar.gz ./usr)
	(cd "$w" && $TAR -czf "$OLDPWD/ipk/taier_${VER}_${arch}.ipk" ./debian-binary ./data.tar.gz ./control.tar.gz)
	rm -rf "$w"
done
ls -l ipk
