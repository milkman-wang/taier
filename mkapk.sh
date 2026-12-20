#!/bin/sh
# 把 dist/ 里的二进制打成 OpenWrt 25+ 用的 apk（apk-tools v3 格式）
# 需要 Linux 上的 apk-tools v3（例如 Alpine 的 apk.static）：APK=/path/to/apk sh mkapk.sh [架构...]
# 非 root 运行时需要 fakeroot。包未签名，安装：apk add --allow-untrusted taier-*.apk
set -e
cd "$(dirname "$0")"
APK=${APK:-apk}
VER=$(sed -n 's/^#define VERSION "\(.*\)"/\1/p' taier.c)-r1
MAP="aarch64_cortex-a53:aarch64 aarch64_cortex-a72:aarch64 aarch64_cortex-a76:aarch64 aarch64_generic:aarch64 x86_64:x86_64
arm_cortex-a7_neon-vfpv4:armv7 mipsel_24kc:mipsel mipsel_24kc_24kf:mipsel mipsel_74kc:mipsel mips_24kc:mips riscv64_generic:riscv64"
FR=""
[ "$(id -u)" = 0 ] || FR=fakeroot
mkdir -p apk
for pair in $MAP; do
	arch=${pair%%:*}; bin=${pair#*:}
	[ $# -gt 0 ] && case " $* " in *" $arch "*) ;; *) continue ;; esac
	w=$(mktemp -d)
	install -d "$w/usr/bin"
	install -m 755 "dist/taier-$bin" "$w/usr/bin/taier"
	SOURCE_DATE_EPOCH=0 $FR "$APK" mkpkg \
		--info "name:taier" \
		--info "version:$VER" \
		--info "description:全球网测（GlobalSpeed）三网节点测速：识别本机线路，按官方推荐自动选点，静态单文件" \
		--info "arch:$arch" \
		--info "license:MIT" \
		--info "origin:taier" \
		--info "url:https://github.com/milkman-wang/taier" \
		--info "maintainer:milkman-wang" \
		--files "$w" \
		--output "apk/taier-$VER-$arch.apk"
	rm -rf "$w"
done
# luci-app-taier（与架构无关）
if [ $# -eq 0 ] || case " $* " in *" luci "*) true ;; *) false ;; esac; then
	w=$(mktemp -d)
	mkdir -p "$w/www"
	cp -R luci-app-taier/root/. "$w/"
	cp -R luci-app-taier/htdocs/. "$w/www/"
	chmod 755 "$w/usr/libexec/rpcd/luci.taier"
	SOURCE_DATE_EPOCH=0 $FR "$APK" mkpkg \
		--info "name:luci-app-taier" \
		--info "version:$VER" \
		--info "description:taier 三网测速的 LuCI 界面（服务 → 三网测速）" \
		--info "arch:noarch" \
		--info "license:MIT" \
		--info "origin:taier" \
		--info "url:https://github.com/milkman-wang/taier" \
		--info "maintainer:milkman-wang" \
		--info "depends:taier luci-base rpcd" \
		--script "post-install:luci-app-taier/postinst" \
		--script "post-upgrade:luci-app-taier/postinst" \
		--files "$w" \
		--output "apk/luci-app-taier-$VER.apk"
	rm -rf "$w"
fi
ls -l apk
