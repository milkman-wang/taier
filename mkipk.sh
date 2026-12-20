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
# luci-app-taier（与架构无关）
if [ $# -eq 0 ] || case " $* " in *" luci "*) true ;; *) false ;; esac; then
	w=$(mktemp -d)
	mkdir -p "$w/data/www" "$w/ctrl"
	cp -R luci-app-taier/root/. "$w/data/"
	cp -R luci-app-taier/htdocs/. "$w/data/www/"
	chmod 755 "$w/data/usr/libexec/rpcd/luci.taier"
	size=$(du -sk "$w/data" | cut -f1)
	cat > "$w/ctrl/control" <<CTL
Package: luci-app-taier
Version: $VER
Depends: taier, luci-base, rpcd
Source: taier
URL: https://github.com/milkman-wang/taier
Maintainer: milkman-wang
License: MIT
Section: luci
Architecture: all
Installed-Size: $((size * 1024))
Description: taier 三网测速的 LuCI 界面（服务 → 三网测速）
CTL
	install -m 755 luci-app-taier/postinst "$w/ctrl/postinst"
	echo "2.0" > "$w/debian-binary"
	(cd "$w/ctrl" && $TAR -czf ../control.tar.gz ./control ./postinst)
	(cd "$w/data" && $TAR -czf ../data.tar.gz .)
	(cd "$w" && $TAR -czf "$OLDPWD/ipk/luci-app-taier_${VER}_all.ipk" ./debian-binary ./data.tar.gz ./control.tar.gz)
	rm -rf "$w"
fi
ls -l ipk
