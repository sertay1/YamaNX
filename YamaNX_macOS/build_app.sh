#!/usr/bin/env bash
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
cd "$SCRIPT_DIR"

APP_NAME="YamaNX"
EXEC_NAME="YamaNXMac"
DIST_DIR="$SCRIPT_DIR/dist"
APP_DIR="$DIST_DIR/${APP_NAME}.app"
CONTENTS_DIR="$APP_DIR/Contents"
MACOS_DIR="$CONTENTS_DIR/MacOS"
FRAMEWORKS_DIR="$CONTENTS_DIR/Frameworks"
RESOURCES_DIR="$CONTENTS_DIR/Resources"

echo "==> [1/5] YamaNXMac Release derlemesi alınıyor..."
swift build -c release

BIN_PATH="$(swift build -c release --show-bin-path)/$EXEC_NAME"
if [[ ! -f "$BIN_PATH" ]]; then
    echo "HATA: Derlenen ikili dosya bulunamadı: $BIN_PATH" >&2
    exit 1
fi

echo "==> [2/5] ${APP_NAME}.app paket dizini hazırlanıyor..."
rm -rf "$APP_DIR"
mkdir -p "$MACOS_DIR" "$FRAMEWORKS_DIR" "$RESOURCES_DIR"

cp "$BIN_PATH" "$MACOS_DIR/$EXEC_NAME"
chmod +x "$MACOS_DIR/$EXEC_NAME"

# Copy offline fallback yamalar.txt catalog and bundled verified local patches
if [[ -f "$SCRIPT_DIR/../YamaNX_PC/yamalar.txt" ]]; then
    cp "$SCRIPT_DIR/../YamaNX_PC/yamalar.txt" "$RESOURCES_DIR/yamalar.txt"
fi
if [[ -d "$SCRIPT_DIR/Resources/local_patches" ]]; then
    cp -R "$SCRIPT_DIR/Resources/local_patches" "$RESOURCES_DIR/local_patches"
fi

echo "==> [3/5] Uygulama ikonu üretiliyor..."
ICON_SRC="$SCRIPT_DIR/../YamaNX_iOS/YamaNX/Assets.xcassets/AppIcon.appiconset/app_icon_1024.png"
if [[ -f "$ICON_SRC" ]]; then
    ICONSET_DIR="$(mktemp -d)/AppIcon.iconset"
    mkdir -p "$ICONSET_DIR"
    sips -z 16 16     "$ICON_SRC" --out "$ICONSET_DIR/icon_16x16.png"      >/dev/null
    sips -z 32 32     "$ICON_SRC" --out "$ICONSET_DIR/icon_16x16@2x.png"   >/dev/null
    sips -z 32 32     "$ICON_SRC" --out "$ICONSET_DIR/icon_32x32.png"      >/dev/null
    sips -z 64 64     "$ICON_SRC" --out "$ICONSET_DIR/icon_32x32@2x.png"   >/dev/null
    sips -z 128 128   "$ICON_SRC" --out "$ICONSET_DIR/icon_128x128.png"    >/dev/null
    sips -z 256 256   "$ICON_SRC" --out "$ICONSET_DIR/icon_128x128@2x.png" >/dev/null
    sips -z 256 256   "$ICON_SRC" --out "$ICONSET_DIR/icon_256x256.png"    >/dev/null
    sips -z 512 512   "$ICON_SRC" --out "$ICONSET_DIR/icon_256x256@2x.png" >/dev/null
    sips -z 512 512   "$ICON_SRC" --out "$ICONSET_DIR/icon_512x512.png"    >/dev/null
    cp "$ICON_SRC" "$ICONSET_DIR/icon_512x512@2x.png"
    iconutil -c icns "$ICONSET_DIR" -o "$RESOURCES_DIR/AppIcon.icns"
    rm -rf "$(dirname "$ICONSET_DIR")"
fi

echo "==> [4/5] libmtp ve libusb kütüphaneleri .app içine gömülüyor..."
BREW_PREFIX="$(brew --prefix)"
LIBMTP_SRC="$BREW_PREFIX/opt/libmtp/lib/libmtp.9.dylib"
LIBUSB_SRC="$BREW_PREFIX/opt/libusb/lib/libusb-1.0.0.dylib"

if [[ -f "$LIBMTP_SRC" && -f "$LIBUSB_SRC" ]]; then
    cp "$LIBMTP_SRC" "$FRAMEWORKS_DIR/libmtp.9.dylib"
    cp "$LIBUSB_SRC" "$FRAMEWORKS_DIR/libusb-1.0.0.dylib"
    chmod 755 "$FRAMEWORKS_DIR/libmtp.9.dylib" "$FRAMEWORKS_DIR/libusb-1.0.0.dylib"

    install_name_tool -id "@rpath/libmtp.9.dylib" "$FRAMEWORKS_DIR/libmtp.9.dylib"
    install_name_tool -id "@rpath/libusb-1.0.0.dylib" "$FRAMEWORKS_DIR/libusb-1.0.0.dylib"

    # Point libmtp -> bundled libusb
    OLD_USB_DEP=$(otool -L "$FRAMEWORKS_DIR/libmtp.9.dylib" | awk '/libusb-1\.0\.0\.dylib/ {print $1}')
    if [[ -n "$OLD_USB_DEP" ]]; then
        install_name_tool -change "$OLD_USB_DEP" "@rpath/libusb-1.0.0.dylib" "$FRAMEWORKS_DIR/libmtp.9.dylib"
    fi

    # Point executable -> bundled libmtp
    OLD_MTP_DEP=$(otool -L "$MACOS_DIR/$EXEC_NAME" | awk '/libmtp\.9\.dylib/ {print $1}')
    if [[ -n "$OLD_MTP_DEP" ]]; then
        install_name_tool -change "$OLD_MTP_DEP" "@rpath/libmtp.9.dylib" "$MACOS_DIR/$EXEC_NAME"
    fi
fi

cat > "$CONTENTS_DIR/Info.plist" <<EOF
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<dict>
    <key>CFBundleDevelopmentRegion</key>
    <string>tr</string>
    <key>CFBundleDisplayName</key>
    <string>YamaNX</string>
    <key>CFBundleExecutable</key>
    <string>${EXEC_NAME}</string>
    <key>CFBundleIconFile</key>
    <string>AppIcon</string>
    <key>CFBundleIdentifier</key>
    <string>com.sertay.yamanx.macos</string>
    <key>CFBundleInfoDictionaryVersion</key>
    <string>6.0</string>
    <key>CFBundleName</key>
    <string>YamaNX</string>
    <key>CFBundlePackageType</key>
    <string>APPL</string>
    <key>CFBundleShortVersionString</key>
    <string>2.2.0</string>
    <key>CFBundleVersion</key>
    <string>1</string>
    <key>LSMinimumSystemVersion</key>
    <string>13.0</string>
    <key>NSHighResolutionCapable</key>
    <true/>
    <key>NSAppTransportSecurity</key>
    <dict>
        <key>NSAllowsArbitraryLoads</key>
        <true/>
    </dict>
</dict>
</plist>
EOF

echo "==> [5/5] Ad-hoc kod imzası uygulanıyor..."
codesign --force --deep --sign - "$APP_DIR"

echo "✓ Başarıyla üretildi: $APP_DIR"
