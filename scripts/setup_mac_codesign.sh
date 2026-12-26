#!/bin/bash
set -euo pipefail

BUILD_DIR="$HOME/code/local-rdp/build"
APP_DIR="$BUILD_DIR/LocalRDPServer.app"
KC="$BUILD_DIR/localrdp-sign.keychain-db"
KC_PASS="localrdp-dev-sign"
CERT_CN="LocalRDP Dev Signing"

mkdir -p "$BUILD_DIR/certs"

if [ ! -f "$BUILD_DIR/certs/codesign.p12" ]; then
    cat > "$BUILD_DIR/certs/ext.cnf" << 'CNF'
[req]
distinguished_name = dn
x509_extensions = v3_ext
prompt = no

[dn]
CN = LocalRDP Dev Signing

[v3_ext]
keyUsage = critical, digitalSignature
extendedKeyUsage = critical, codeSigning
basicConstraints = critical, CA:false
CNF
    openssl req -x509 -newkey rsa:2048 -nodes \
        -keyout "$BUILD_DIR/certs/codesign.key" \
        -out "$BUILD_DIR/certs/codesign.crt" \
        -days 3650 \
        -config "$BUILD_DIR/certs/ext.cnf"
    openssl pkcs12 -export -legacy \
        -out "$BUILD_DIR/certs/codesign.p12" \
        -inkey "$BUILD_DIR/certs/codesign.key" \
        -in "$BUILD_DIR/certs/codesign.crt" \
        -passout pass:"$KC_PASS" 2>/dev/null || \
    openssl pkcs12 -export \
        -out "$BUILD_DIR/certs/codesign.p12" \
        -inkey "$BUILD_DIR/certs/codesign.key" \
        -in "$BUILD_DIR/certs/codesign.crt" \
        -passout pass:"$KC_PASS"
fi

if [ ! -f "$KC" ]; then
    security create-keychain -p "$KC_PASS" "$KC"
    security set-keychain-settings "$KC"
    security unlock-keychain -p "$KC_PASS" "$KC"
    security import "$BUILD_DIR/certs/codesign.p12" -k "$KC" -P "$KC_PASS" -T /usr/bin/codesign
    security set-key-partition-list -S apple-tool:,apple:,codesign: -s -k "$KC_PASS" "$KC"
else
    security unlock-keychain -p "$KC_PASS" "$KC"
fi

codesign --force --keychain "$KC" --sign "$CERT_CN" --identifier "com.localrdp.server" "$APP_DIR"
echo "--- Designated Requirement ---"
codesign -d -r - "$APP_DIR" 2>&1
echo "--- Verify ---"
codesign --verify --verbose=2 "$APP_DIR" 2>&1 || true
