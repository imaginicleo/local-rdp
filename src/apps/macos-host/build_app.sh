#!/bin/bash
set -euo pipefail

ROOT_DIR="$HOME/code/local-rdp"
SERVER_DIR="$ROOT_DIR/src/apps/macos-host"
BUILD_DIR="$ROOT_DIR/build"
APP_DIR="$BUILD_DIR/LocalRDPServer.app"
CONTENTS="$APP_DIR/Contents"
MACOS_DIR="$CONTENTS/MacOS"
KC="$BUILD_DIR/localrdp-sign.keychain-db"
KC_PASS="localrdp-dev-sign"
CERT_CN="LocalRDP Dev Signing"

# Sync single-source-of-truth headers and C++23 RDP core into SwiftPM package tree
mkdir -p "$SERVER_DIR/Sources/RDPCoreCpp/c_include"
cp -f "$ROOT_DIR/src/common/proto/local_rdp_proto.h" "$SERVER_DIR/Sources/ObjCBridge/include/local_rdp_proto.h"
cp -f "$ROOT_DIR/src/common/rdp/include/rdp_server_c.h" "$SERVER_DIR/Sources/RDPCoreCpp/c_include/rdp_server_c.h"
cp -f "$ROOT_DIR/src/common/rdp/include/rdp_crypto.h" "$SERVER_DIR/Sources/RDPCoreCpp/rdp_crypto.h"
cp -f "$ROOT_DIR/src/common/rdp/include/rdp_nla.h" "$SERVER_DIR/Sources/RDPCoreCpp/rdp_nla.h"
cp -f "$ROOT_DIR/src/common/rdp/include/rdp_protocol.h" "$SERVER_DIR/Sources/RDPCoreCpp/rdp_protocol.h"
cp -f "$ROOT_DIR/src/common/rdp/include/rdp_session.h" "$SERVER_DIR/Sources/RDPCoreCpp/rdp_session.h"
cp -f "$ROOT_DIR/src/common/rdp/src/"*.cpp "$SERVER_DIR/Sources/RDPCoreCpp/"

# Ensure TLS PKCS#12 server certificate exists for standard RDP (:3389)
mkdir -p "$BUILD_DIR/certs"
if [ ! -f "$BUILD_DIR/certs/rdp_tls.p12" ]; then
    cat > "$BUILD_DIR/certs/rdp_tls.cnf" << 'CNF'
[req]
distinguished_name = dn
x509_extensions = v3_ext
prompt = no

[dn]
CN = macmini.local

[v3_ext]
keyUsage = critical, digitalSignature, keyEncipherment
extendedKeyUsage = serverAuth
subjectAltName = DNS:localhost, IP:127.0.0.1
CNF
    openssl req -x509 -newkey rsa:2048 -nodes \
        -keyout "$BUILD_DIR/certs/rdp_tls.key" \
        -out "$BUILD_DIR/certs/rdp_tls.crt" \
        -days 3650 \
        -config "$BUILD_DIR/certs/rdp_tls.cnf"
    openssl pkcs12 -export -legacy \
        -out "$BUILD_DIR/certs/rdp_tls.p12" \
        -inkey "$BUILD_DIR/certs/rdp_tls.key" \
        -in "$BUILD_DIR/certs/rdp_tls.crt" \
        -passout pass:localrdp-tls 2>/dev/null || \
    openssl pkcs12 -export \
        -out "$BUILD_DIR/certs/rdp_tls.p12" \
        -inkey "$BUILD_DIR/certs/rdp_tls.key" \
        -in "$BUILD_DIR/certs/rdp_tls.crt" \
        -passout pass:localrdp-tls
fi

TLS_KC="$BUILD_DIR/rdp-tls.keychain-db"
if [ ! -f "$TLS_KC" ]; then
    security create-keychain -p "localrdp-tls" "$TLS_KC"
    security set-keychain-settings "$TLS_KC"
    security unlock-keychain -p "localrdp-tls" "$TLS_KC"
    security import "$BUILD_DIR/certs/rdp_tls.p12" -k "$TLS_KC" -P "localrdp-tls" -A
else
    security unlock-keychain -p "localrdp-tls" "$TLS_KC"
fi

cd "$SERVER_DIR"
echo "=== Building LocalRDPServer + RDPCoreCpp (C++23, release) ==="
swift build -c release

BIN_PATH="$SERVER_DIR/.build/release/LocalRDPServer"
mkdir -p "$MACOS_DIR"
cp -f "$BIN_PATH" "$MACOS_DIR/LocalRDPServer"
chmod +x "$MACOS_DIR/LocalRDPServer"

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
    <string>2</string>
    <key>CFBundleShortVersionString</key>
    <string>0.3.0</string>
    <key>CFBundlePackageType</key>
    <string>APPL</string>
    <key>LSUIElement</key>
    <true/>
    <key>NSScreenCaptureUsageDescription</key>
    <string>LocalRDPServer needs Screen Recording permission to stream the Mac desktop.</string>
</dict>
</plist>
PLIST

echo "=== Signing LocalRDPServer.app with persistent certificate ==="
security unlock-keychain -p "$KC_PASS" "$KC"
codesign --force --keychain "$KC" --sign "$CERT_CN" --identifier "com.localrdp.server" "$APP_DIR"
codesign --verify --verbose=1 "$APP_DIR"
echo "=== Build complete: $APP_DIR ==="
