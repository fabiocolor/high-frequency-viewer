#!/bin/bash
# Builds HighFrequencyView.app (Apple silicon and Intel), tests it and makes the disk image.
#   installers/mac/build.sh
# Signing for other Macs: set HF_SIGN_IDENTITY to a "Developer ID Application" certificate and
# HF_NOTARY_PROFILE to a profile stored with `xcrun notarytool store-credentials`. Without them the
# app is signed for local use only: macOS warns on first opening, and asks for the Screen Recording
# permission again after every new build.
set -euo pipefail
cd "$(dirname "$0")/../.."
unset SDKROOT
VERSION=$(sed -n 's/^project(HighFrequencyViewer VERSION \([0-9.]*\).*/\1/p' CMakeLists.txt)
cmake -S . -B build -DCMAKE_OSX_SYSROOT="$(xcrun --sdk macosx --show-sdk-path)"
cmake --build build -j "$(sysctl -n hw.ncpu)"
HF_REQUIRE_BUILD=1 python3 -m pytest tests -q

OUT=build/installer
STAGE=$(mktemp -d)
trap 'rm -rf "$STAGE"' EXIT
mkdir -p "$OUT"
APP="$STAGE/High frequency view.app"
ditto build/macos/viewer/HighFrequencyView.app "$APP"
codesign --force --options runtime ${HF_SIGN_IDENTITY:+--timestamp} --sign "${HF_SIGN_IDENTITY:--}" "$APP"
codesign --verify --strict "$APP"
ln -s /Applications "$STAGE/Applications"
DMG="$OUT/HighFrequencyView-$VERSION.dmg"
hdiutil create -quiet -ov -volname "High frequency view" -srcfolder "$STAGE" -format UDZO "$DMG"
if [ -n "${HF_SIGN_IDENTITY:-}" ]; then codesign --timestamp --sign "$HF_SIGN_IDENTITY" "$DMG"; fi
if [ -n "${HF_NOTARY_PROFILE:-}" ]; then
  xcrun notarytool submit "$DMG" --keychain-profile "$HF_NOTARY_PROFILE" --wait
  xcrun stapler staple "$DMG"
fi
echo "$DMG"
