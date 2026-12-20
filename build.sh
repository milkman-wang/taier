#!/bin/sh
# 交叉编译全部架构：sh build.sh   （需要 zig，不在 PATH 里就用 ZIG=/path/to/zig sh build.sh）
set -e
cd "$(dirname "$0")"
ZIG=${ZIG:-zig}
rm -rf dist; mkdir -p dist
for t in aarch64-linux-musl x86_64-linux-musl arm-linux-musleabihf arm-linux-musleabi mipsel-linux-musleabi mips-linux-musleabi riscv64-linux-musl; do
	case $t in
		arm-linux-musleabi) name=armv5 ;;
		arm-linux-musleabihf) name=armv7 ;;
		mips*-linux-musleabi) name=${t%%-*}; extra="-msoft-float" ;;
		*) name=${t%%-*} ;;
	esac
	cpu=""
	[ "$name" = armv7 ] && cpu="-mcpu=cortex_a7"
	[ "$name" = armv5 ] && cpu="-mcpu=arm926ej_s"
	"$ZIG" cc -target "$t" $cpu ${extra:-} -Os -static -s -Wall -Wextra \
		-ffunction-sections -fdata-sections -Wl,--gc-sections -fno-asynchronous-unwind-tables \
		-o "dist/taier-$name" taier.c
	extra=""
done
ls -l dist
