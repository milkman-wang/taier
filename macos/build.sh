#!/bin/sh
# 构建 macOS App：sh macos/build.sh  → macos/build/Taier.app（arm64 + x86_64，macOS 14+）
set -e
cd "$(dirname "$0")"
B=build
APP=$B/Taier.app
VER=$(sed -n 's/^#define VERSION "\(.*\)"/\1/p' ../taier.c)
rm -rf "$APP" && mkdir -p "$APP/Contents/MacOS" "$APP/Contents/Resources"

# 测速引擎（同仓库 taier.c）。不能叫 taier：文件系统不分大小写，会和界面程序 Taier 撞名
clang -O2 -arch arm64 -arch x86_64 -mmacosx-version-min=14.0 -o "$APP/Contents/MacOS/taier-cli" ../taier.c

# 界面
for a in arm64 x86_64; do
	swiftc -swift-version 5 -O -parse-as-library -target $a-apple-macos14 -o "$B/ui-$a" TaierApp.swift
done
lipo -create -output "$APP/Contents/MacOS/Taier" "$B/ui-arm64" "$B/ui-x86_64"
rm -f "$B"/ui-*

# 图标
if [ ! -f "$B/AppIcon.icns" ]; then
	swiftc -O -o "$B/make_icon" make_icon.swift
	"$B/make_icon" "$B/icon1024.png"
	mkdir -p "$B/AppIcon.iconset"
	for s in 16 32 128 256 512; do
		sips -z $s $s "$B/icon1024.png" --out "$B/AppIcon.iconset/icon_${s}x${s}.png" >/dev/null
		sips -z $((s * 2)) $((s * 2)) "$B/icon1024.png" --out "$B/AppIcon.iconset/icon_${s}x${s}@2x.png" >/dev/null
	done
	iconutil -c icns "$B/AppIcon.iconset" -o "$B/AppIcon.icns"
fi
cp "$B/AppIcon.icns" "$APP/Contents/Resources/AppIcon.icns"

cat > "$APP/Contents/Info.plist" <<PLIST
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<dict>
	<key>CFBundleExecutable</key><string>Taier</string>
	<key>CFBundleIdentifier</key><string>io.github.milkman-wang.taier</string>
	<key>CFBundleName</key><string>三网测速</string>
	<key>CFBundleDisplayName</key><string>三网测速</string>
	<key>CFBundleIconFile</key><string>AppIcon</string>
	<key>CFBundlePackageType</key><string>APPL</string>
	<key>CFBundleShortVersionString</key><string>$VER</string>
	<key>CFBundleVersion</key><string>$VER</string>
	<key>LSMinimumSystemVersion</key><string>14.0</string>
	<key>LSApplicationCategoryType</key><string>public.app-category.utilities</string>
	<key>NSHighResolutionCapable</key><true/>
</dict>
</plist>
PLIST
codesign --force --deep -s - "$APP"
ls -l "$APP/Contents/MacOS"
