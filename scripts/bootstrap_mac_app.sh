#!/bin/bash
set -euo pipefail

APP_DIR="$HOME/code/local-rdp/build/LocalRDPServer.app"
CONTENTS="$APP_DIR/Contents"
MACOS_DIR="$CONTENTS/MacOS"
mkdir -p "$MACOS_DIR"

cat > "$CONTENTS/Info.plist" << 'PLIST'
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<dict>
    <key>CFBundleIdentifier</key>
    <string>com.localrdp.server</string>
    <key>CFBundleName</key>
    <string>LocalRDPServer</string>
    <key>CFBundleExecutable</key>
    <string>LocalRDPServer</string>
    <key>CFBundleVersion</key>
    <string>1</string>
    <key>CFBundleShortVersionString</key>
    <string>0.1.0</string>
    <key>CFBundlePackageType</key>
    <string>APPL</string>
    <key>LSUIElement</key>
    <true/>
    <key>NSScreenCaptureUsageDescription</key>
    <string>LocalRDPServer needs Screen Recording permission to stream the Mac desktop.</string>
</dict>
</plist>
PLIST

TMP_SRC="/tmp/localrdp_probe.swift"
cat > "$TMP_SRC" << 'SWIFT'
import Foundation
import CoreGraphics
import ApplicationServices

let hasVD = NSClassFromString("CGVirtualDisplay") != nil
let hasVDDesc = NSClassFromString("CGVirtualDisplayDescriptor") != nil
let hasVDSettings = NSClassFromString("CGVirtualDisplaySettings") != nil
let hasVDMode = NSClassFromString("CGVirtualDisplayMode") != nil
let screenRec = CGPreflightScreenCaptureAccess()
let ax = AXIsProcessTrusted()
print("CGVirtualDisplay=\(hasVD) Descriptor=\(hasVDDesc) Settings=\(hasVDSettings) Mode=\(hasVDMode)")
print("ScreenRecording=\(screenRec) Accessibility=\(ax)")
SWIFT

swiftc "$TMP_SRC" -o "$MACOS_DIR/LocalRDPServer"

echo "--- Testing codesign with Apple Development cert ---"
SIGN_ID="897843CD98F2409D83BBB62DA8567007921D4B18"
if codesign --force --sign "$SIGN_ID" --identifier "com.localrdp.server" "$APP_DIR" 2>&1; then
    echo "CODESIGN_MODE=apple_dev"
    codesign -dv --verbose=2 "$APP_DIR" 2>&1 | grep -E "Identifier|Authority|TeamIdentifier|Signature" || true
else
    echo "CODESIGN_MODE=adhoc_fallback"
    codesign --force --sign - --identifier "com.localrdp.server" "$APP_DIR"
fi

echo "--- Firewall ---"
/usr/libexec/ApplicationFirewall/socketfilterfw --getglobalstate 2>&1 || true

echo "--- Running probe ---"
"$MACOS_DIR/LocalRDPServer"
