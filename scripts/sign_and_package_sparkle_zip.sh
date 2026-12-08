#!/bin/bash

# Sign + notarize Snapmaker Orca.app, then produce a Sparkle update zip.
# Based on scripts/sign_and_package.sh, but outputs .zip instead of .dmg.
#
# Usage:
#   ./scripts/sign_and_package_sparkle_zip.sh [arm64|x86_64] [app_path]
#
# Env (same as sign_and_package.sh):
#   CERTIFICATE_ID
#   NOTARY_KEYCHAIN_PROFILE
#   or NOTARY_APPLE_ID + NOTARY_TEAM_ID + NOTARY_PASSWORD
#
# Default app:
#   build/<arch>/Snapmaker_Orca/Snapmaker Orca.app
#
# Output:
#   build/<arch>/sparkle_zip/Snapmaker_Orca_<version>_<arch>.zip

set -euo pipefail

ARCH="${1:-$(uname -m)}"
case "$ARCH" in
    arm64|aarch64) ARCH="arm64" ;;
    x86_64|x86-64|amd64) ARCH="x86_64" ;;
    *)
        echo "Error: unsupported architecture $ARCH"
        echo "Usage: $0 [arm64|x86_64] [app_path]"
        exit 1
        ;;
esac

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
PROJECT_DIR="$(cd "$SCRIPT_DIR/.." && pwd)"
BUILD_DIR="$PROJECT_DIR/build/$ARCH"
APP_NAME="Snapmaker_Orca"
APP_NAME_EX="Snapmaker Orca"

ENTITLEMENTS="$PROJECT_DIR/scripts/disable_validation.entitlements"

CERTIFICATE_ID="${CERTIFICATE_ID:-}"
NOTARY_APPLE_ID="${NOTARY_APPLE_ID:-}"
NOTARY_TEAM_ID="${NOTARY_TEAM_ID:-}"
NOTARY_PASSWORD="${NOTARY_PASSWORD:-}"
NOTARY_KEYCHAIN_PROFILE="${NOTARY_KEYCHAIN_PROFILE:-}"

if [ -n "$CERTIFICATE_ID" ]; then
    SIGN_IDENTITY="$CERTIFICATE_ID"
    SIGN_MODE="Developer ID"
else
    SIGN_IDENTITY="-"
    SIGN_MODE="ad-hoc"
fi

ENABLE_NOTARY=0
if [ "$SIGN_IDENTITY" != "-" ]; then
    if [ -n "$NOTARY_KEYCHAIN_PROFILE" ]; then
        ENABLE_NOTARY=1
    elif [ -n "$NOTARY_APPLE_ID" ] && [ -n "$NOTARY_TEAM_ID" ] && [ -n "$NOTARY_PASSWORD" ]; then
        ENABLE_NOTARY=1
    fi
fi

codesign_item() {
    if [ "$SIGN_IDENTITY" = "-" ]; then
        codesign --force --verbose --options runtime --sign "$SIGN_IDENTITY" "$@"
    else
        codesign --force --verbose --options runtime --timestamp --sign "$SIGN_IDENTITY" "$@"
    fi
}

# shellcheck source=macos_sign_framework_bundle.sh
source "$SCRIPT_DIR/macos_sign_framework_bundle.sh"

echo "=========================================="
echo "Sparkle zip: sign / notarize / package"
echo "=========================================="
echo "Arch: $ARCH"
echo "Certificate: ${CERTIFICATE_ID:-not set, using ad-hoc signing}"
echo "TEAM_ID: ${NOTARY_TEAM_ID:-not set}"
echo "Signing: $SIGN_MODE"
echo "Notarization: $([ "$ENABLE_NOTARY" -eq 1 ] && echo enabled || echo skipped)"
echo "Project dir: $PROJECT_DIR"
echo

# --------------------------------------------
# Locate source app
# --------------------------------------------
if [ -n "${2:-}" ]; then
    SOURCE_APP="$2"
else
    SOURCE_APP=""
    for possible_path in \
        "$BUILD_DIR/Snapmaker_Orca/$APP_NAME_EX.app" \
        "$BUILD_DIR/src/Release/$APP_NAME_EX.app" \
        "$BUILD_DIR/src/Release/$APP_NAME.app" \
        "$BUILD_DIR/src/$APP_NAME_EX.app" \
        "$BUILD_DIR/src/$APP_NAME.app"
    do
        if [ -d "$possible_path" ]; then
            SOURCE_APP="$possible_path"
            break
        fi
    done
fi

if [ -z "${SOURCE_APP:-}" ] || [ ! -d "$SOURCE_APP" ]; then
    echo "Error: app not found"
    echo "Expected: $BUILD_DIR/Snapmaker_Orca/$APP_NAME_EX.app"
    exit 1
fi

VERSION="$(/usr/libexec/PlistBuddy -c 'Print :CFBundleShortVersionString' "$SOURCE_APP/Contents/Info.plist" 2>/dev/null || true)"
BUNDLE_VERSION="$(/usr/libexec/PlistBuddy -c 'Print :CFBundleVersion' "$SOURCE_APP/Contents/Info.plist" 2>/dev/null || true)"
if [ -z "$VERSION" ]; then
    echo "Error: cannot read CFBundleShortVersionString from $SOURCE_APP"
    exit 1
fi

ZIP_NAME="Snapmaker_Orca_${VERSION}_${ARCH}.zip"
OUT_DIR="$BUILD_DIR/sparkle_zip"
WORK_DIR="$OUT_DIR/work"
STAGING_DIR="$WORK_DIR/staging"
FINAL_ZIP="$OUT_DIR/$ZIP_NAME"

echo "Source app: $SOURCE_APP"
echo "CFBundleShortVersionString: $VERSION"
echo "CFBundleVersion: ${BUNDLE_VERSION:-<empty>}"
echo "Output zip: $FINAL_ZIP"
echo

rm -rf "$WORK_DIR"
mkdir -p "$STAGING_DIR" "$OUT_DIR"

# --------------------------------------------
# Step 1: Copy + sanitize
# --------------------------------------------
echo "=========================================="
echo "Step 1/5: Copy app"
echo "=========================================="
# Keep the user-facing app name inside the zip.
cp -R "$SOURCE_APP" "$STAGING_DIR/$APP_NAME_EX.app"
FINAL_APP="$STAGING_DIR/$APP_NAME_EX.app"

find "$FINAL_APP" -name '.DS_Store' -delete
rm -f "$FINAL_APP/Contents/PkgInfo" 2>/dev/null || true

# Repair Sparkle.framework if CMake expanded its symlinks (codesign ambiguous bundle).
refresh_sparkle_framework_if_needed "$FINAL_APP" "$PROJECT_DIR"

echo "Clearing extended attributes..."
xattr -cr "$FINAL_APP" 2>/dev/null || {
    find "$FINAL_APP" -type f -exec sh -c 'xattr -c "$1" 2>/dev/null || true' _ {} \;
}

APP_MACOS_DIR="$FINAL_APP/Contents/MacOS"
APP_FRAMEWORKS_DIR="$FINAL_APP/Contents/Frameworks"
EXECUTABLE="$APP_MACOS_DIR/$APP_NAME"
mkdir -p "$APP_FRAMEWORKS_DIR"

# Bundle non-system Homebrew/local dylibs (same policy as sign_and_package.sh).
should_skip_bundle_lib() {
    case "$1" in
        libzstd*) return 0 ;;
        *) return 1 ;;
    esac
}

echo "Checking and bundling external libraries..."
EXTERNAL_LIBS="$(otool -L "$EXECUTABLE" | grep -E "opt/homebrew|usr/local|opt/local" | awk '{print $1}' || true)"
if [ -n "$EXTERNAL_LIBS" ]; then
    echo "External dependencies found:"
    echo "$EXTERNAL_LIBS"
    for LIB_PATH in $EXTERNAL_LIBS; do
        if [ -f "$LIB_PATH" ]; then
            LIB_NAME="$(basename "$LIB_PATH")"
            if should_skip_bundle_lib "$LIB_NAME"; then
                echo "Skip: $LIB_NAME"
                continue
            fi
            if command -v realpath >/dev/null 2>&1; then
                REAL_LIB="$(realpath "$LIB_PATH" 2>/dev/null || echo "$LIB_PATH")"
            else
                REAL_LIB="$(perl -MCwd=abs_path -e 'print abs_path(shift)' "$LIB_PATH" 2>/dev/null || echo "$LIB_PATH")"
            fi
            REAL_NAME="$(basename "$REAL_LIB")"
            if [ ! -f "$APP_FRAMEWORKS_DIR/$REAL_NAME" ]; then
                cp "$REAL_LIB" "$APP_FRAMEWORKS_DIR/$REAL_NAME"
                install_name_tool -id "$REAL_NAME" "$APP_FRAMEWORKS_DIR/$REAL_NAME"
                install_name_tool -delete_rpath "@loader_path/../lib" "$APP_FRAMEWORKS_DIR/$REAL_NAME" 2>/dev/null || true
                install_name_tool -delete_rpath "@loader_path/lib" "$APP_FRAMEWORKS_DIR/$REAL_NAME" 2>/dev/null || true
            fi
            install_name_tool -change "$LIB_PATH" "@executable_path/../Frameworks/$REAL_NAME" "$EXECUTABLE" 2>/dev/null || true
            install_name_tool -change "$REAL_LIB" "@executable_path/../Frameworks/$REAL_NAME" "$EXECUTABLE" 2>/dev/null || true
        fi
    done
else
    echo "No external libraries to bundle"
fi

rm -f "$APP_FRAMEWORKS_DIR"/libzstd*.dylib
install_name_tool -delete_rpath "/opt/homebrew/lib" "$EXECUTABLE" 2>/dev/null || true
install_name_tool -delete_rpath "/usr/local/lib" "$EXECUTABLE" 2>/dev/null || true
install_name_tool -delete_rpath "/opt/local/lib" "$EXECUTABLE" 2>/dev/null || true

RESOURCES_LINK="$FINAL_APP/Contents/Resources"
if [ -L "$RESOURCES_LINK" ]; then
    echo "Replacing Resources symlink with a real copy..."
    RESOURCES_TARGET="$(readlink "$RESOURCES_LINK")"
    rm "$RESOURCES_LINK"
    cp -R "$RESOURCES_TARGET" "$RESOURCES_LINK"
fi

# --------------------------------------------
# Step 2: Sign
# --------------------------------------------
echo
echo "=========================================="
echo "Step 2/5: Sign app"
echo "=========================================="
echo "Signing mode: $SIGN_MODE ($SIGN_IDENTITY)"

codesign --remove-signature "$FINAL_APP" 2>/dev/null || true

if [ -d "$APP_FRAMEWORKS_DIR" ]; then
    for framework in "$APP_FRAMEWORKS_DIR"/*.framework; do
        if [ -d "$framework" ]; then
            sign_framework_bundle "$framework"
        fi
    done
    for dylib in "$APP_FRAMEWORKS_DIR"/*.dylib; do
        if [ -f "$dylib" ]; then
            echo "  - Signing: $(basename "$dylib")"
            codesign_item "$dylib"
        fi
    done
fi

if [ -f "$APP_MACOS_DIR/crashpad_handler" ]; then
    echo "  - Signing: crashpad_handler"
    codesign_item "$APP_MACOS_DIR/crashpad_handler"
fi
if [ -f "$APP_MACOS_DIR/Snapmaker Orca Monitor" ]; then
    echo "  - Signing: Snapmaker Orca Monitor"
    codesign_item "$APP_MACOS_DIR/Snapmaker Orca Monitor"
fi

echo "  - Signing app bundle with entitlements"
codesign_item --entitlements "$ENTITLEMENTS" "$FINAL_APP"

echo "Verifying signature..."
codesign -vvv --deep --strict "$FINAL_APP"

# --------------------------------------------
# Step 3: Create zip for notarization / distribution
# --------------------------------------------
echo
echo "=========================================="
echo "Step 3/5: Create zip"
echo "=========================================="
rm -f "$FINAL_ZIP"
# ditto preserves AppleDouble / resource forks correctly for Gatekeeper.
(
    cd "$STAGING_DIR"
    ditto -c -k --sequesterRsrc --keepParent "$APP_NAME_EX.app" "$FINAL_ZIP"
)

ZIP_BYTES="$(stat -f%z "$FINAL_ZIP")"
echo "Zip created: $FINAL_ZIP"
echo "Zip bytes: $ZIP_BYTES"
echo "Zip size: $(du -h "$FINAL_ZIP" | cut -f1)"

# --------------------------------------------
# Step 4: Notarize zip
# --------------------------------------------
echo
echo "=========================================="
echo "Step 4/5: Notarize zip"
echo "=========================================="

if [ "$ENABLE_NOTARY" -eq 0 ]; then
    echo "Notarization skipped."
    if [ "$SIGN_IDENTITY" = "-" ]; then
        echo "  Reason: CERTIFICATE_ID not set (ad-hoc cannot be notarized)."
    else
        echo "  Reason: set NOTARY_KEYCHAIN_PROFILE, or NOTARY_APPLE_ID/TEAM_ID/PASSWORD."
    fi
else
    echo "Submitting zip to Apple notarization..."
    if [ -n "$NOTARY_KEYCHAIN_PROFILE" ]; then
        xcrun notarytool submit "$FINAL_ZIP" \
            --keychain-profile "$NOTARY_KEYCHAIN_PROFILE" \
            --wait \
            --progress
    else
        xcrun notarytool submit "$FINAL_ZIP" \
            --apple-id "$NOTARY_APPLE_ID" \
            --team-id "$NOTARY_TEAM_ID" \
            --password "$NOTARY_PASSWORD" \
            --wait \
            --progress
    fi

    echo
    echo "=========================================="
    echo "Step 5/5: Staple ticket into .app and re-zip"
    echo "=========================================="
    STAPLE_DIR="$WORK_DIR/staple"
    rm -rf "$STAPLE_DIR"
    mkdir -p "$STAPLE_DIR"
    ditto -x -k "$FINAL_ZIP" "$STAPLE_DIR"
    STAPLE_APP="$STAPLE_DIR/$APP_NAME_EX.app"
    if [ ! -d "$STAPLE_APP" ]; then
        echo "Error: unpacked app missing after notarization: $STAPLE_APP"
        exit 1
    fi
    xcrun stapler staple "$STAPLE_APP"
    xcrun stapler validate -v "$STAPLE_APP"
    rm -f "$FINAL_ZIP"
    (
        cd "$STAPLE_DIR"
        ditto -c -k --sequesterRsrc --keepParent "$APP_NAME_EX.app" "$FINAL_ZIP"
    )
    ZIP_BYTES="$(stat -f%z "$FINAL_ZIP")"
    echo "Restapled zip ready: $FINAL_ZIP"
    echo "Zip bytes: $ZIP_BYTES"
fi

# --------------------------------------------
# Summary for upload / appcast
# --------------------------------------------
echo
echo "=========================================="
echo "Done — upload this zip"
echo "=========================================="
echo "App version: $VERSION"
echo "Arch: $ARCH"
echo "Zip path: $FINAL_ZIP"
echo "Zip bytes (FILL_ME_ZIP_BYTE_LENGTH): $ZIP_BYTES"
echo "Signing: $SIGN_MODE"
echo "Notarization: $([ "$ENABLE_NOTARY" -eq 1 ] && echo enabled || echo skipped)"
echo
echo "After upload, fill appcast enclosure:"
echo "  url=https://.../$(basename "$FINAL_ZIP")"
echo "  length=$ZIP_BYTES"
echo "  sparkle:edSignature=<from Sparkle bin/sign_update on this zip>"
echo
echo "Optional EdDSA sign (local Sparkle key, not Apple):"
echo "  /path/to/Sparkle-2.10.1/bin/sign_update \"$FINAL_ZIP\""
echo "=========================================="

# Machine-readable sidecar for convenience
cat > "$OUT_DIR/upload_meta.txt" <<EOF
version=$VERSION
arch=$ARCH
zip_path=$FINAL_ZIP
zip_name=$(basename "$FINAL_ZIP")
zip_bytes=$ZIP_BYTES
signing=$SIGN_MODE
notarization=$([ "$ENABLE_NOTARY" -eq 1 ] && echo enabled || echo skipped)
EOF
echo "Wrote $OUT_DIR/upload_meta.txt"
