#!/usr/bin/env bash
# Builds a signed, notarized macOS installer:  dist/EverythingEQ-<version>.pkg
#
#   /Applications/EverythingEQ.app            standalone app + AUv3 extension
#   /Library/Audio/Plug-Ins/Components/       AUv2
#   /Library/Audio/Plug-Ins/VST3/, CLAP/      VST3, CLAP
#
# Universal (arm64 + x86_64), hardened runtime, timestamped.  Each format is
# a choice in the installer's Customize pane, all on by default.
#
# Needs in the login keychain (see ABOUT.md, D11):
#   - "Developer ID Application: …" and "Developer ID Installer: …" identities
#   - a notarytool profile:  xcrun notarytool store-credentials eeq-notary …
#
# Usage: scripts/release-mac.sh [--no-notarize]
# Env:   EEQ_TEAM_ID (TH49DB7Q57), EEQ_NOTARY_PROFILE (eeq-notary),
#        EEQ_RELEASE_BUILD (build-release)
set -euo pipefail

NOTARIZE=1
for arg in "$@"; do
  case "$arg" in
    --no-notarize) NOTARIZE=0 ;;
    *) echo "usage: $0 [--no-notarize]" >&2; exit 2 ;;
  esac
done

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
BUILD="${EEQ_RELEASE_BUILD:-$ROOT/build-release}"
TEAM="${EEQ_TEAM_ID:-TH49DB7Q57}"
PROFILE="${EEQ_NOTARY_PROFILE:-eeq-notary}"
RES="$ROOT/plugin/resources"
export DEVELOPER_DIR="${DEVELOPER_DIR:-/Applications/Xcode.app/Contents/Developer}"

identity() {  # identity <kind>: the keychain identity's full name
  security find-identity -v ${2:-} | sed -n "s/.*\"\(Developer ID $1: .*($TEAM)\)\"/\1/p" | head -1
}
APP_ID="$(identity Application -p\ codesigning)"
INST_ID="$(identity Installer)"
[ -n "$APP_ID" ] || { echo "No 'Developer ID Application' identity for $TEAM" >&2; exit 1; }
[ -n "$INST_ID" ] || { echo "No 'Developer ID Installer' identity for $TEAM" >&2; exit 1; }
if [ "$NOTARIZE" = 1 ]; then
  xcrun notarytool history --keychain-profile "$PROFILE" >/dev/null ||
    { echo "notarytool profile '$PROFILE' doesn't work" >&2; exit 1; }
fi

VERSION="$(sed -n 's/^project(EverythingEQ VERSION \([0-9.]*\)).*/\1/p' "$ROOT/plugin/CMakeLists.txt")"
echo "== Everything EQ $VERSION, signing as: $APP_ID"

# --- Build -------------------------------------------------------------------
cmake -G Ninja -S "$ROOT/plugin" -B "$BUILD" -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_OSX_ARCHITECTURES="arm64;x86_64" -DEEQ_AUV3=ON -DEEQ_INSTALL_PLUGINS=OFF
cmake --build "$BUILD"

# --- Stage and sign ----------------------------------------------------------
STAGE="$BUILD/release"
rm -rf "$STAGE"
mkdir -p "$STAGE/roots"/{app,au,vst3,clap} "$STAGE/pkgs"
ditto "$BUILD/out/EverythingEQ.app" "$STAGE/roots/app/EverythingEQ.app"
ditto "$BUILD/out/EverythingEQ.component" "$STAGE/roots/au/EverythingEQ.component"
ditto "$BUILD/out/EverythingEQ.vst3" "$STAGE/roots/vst3/EverythingEQ.vst3"
ditto "$BUILD/out/EverythingEQ.clap" "$STAGE/roots/clap/EverythingEQ.clap"

# The licenses travel inside every bundle (before signing seals them).
for b in "$STAGE"/roots/*/*; do
  cp "$ROOT/LICENSE" "$ROOT/THIRD_PARTY_NOTICES.md" "$b/Contents/Resources/"
done
# No extended attributes (they'd ship as "._" files in the package).
xattr -cr "$STAGE/roots"

sign() {  # sign <path> [codesign args…]
  local path="$1"; shift
  codesign --force --sign "$APP_ID" --options runtime --timestamp "$@" "$path"
}
APP="$STAGE/roots/app/EverythingEQ.app"
# Inside out: the AUv3's framework, then its (sandboxed) extension, then the app.
sign "$APP/Contents/Frameworks/EverythingEQAU.framework"
sign "$APP/Contents/PlugIns/EverythingEQAUv3.appex" \
  --entitlements "$RES/EverythingEQ-AUv3.entitlements"
sign "$APP" --entitlements "$RES/EverythingEQ-app.entitlements"
sign "$STAGE/roots/au/EverythingEQ.component"
sign "$STAGE/roots/vst3/EverythingEQ.vst3"
sign "$STAGE/roots/clap/EverythingEQ.clap"

for b in "$APP" "$STAGE"/roots/{au,vst3,clap}/*; do
  codesign --verify --deep --strict "$b"
  arch="$(lipo -archs "$b/Contents/MacOS/$(defaults read "$b/Contents/Info" CFBundleExecutable)")"
  [ "$arch" = "x86_64 arm64" ] || { echo "$b is not universal ($arch)" >&2; exit 1; }
done

# --- Package -----------------------------------------------------------------
component() {  # component <name> <install-location>
  local name="$1" dest="$2" plist="$STAGE/$1.plist"
  pkgbuild --analyze --root "$STAGE/roots/$name" "$plist" >/dev/null
  # Install where we say, even if a bundle with the same ID is elsewhere on
  # the disk (a build tree, say): Installer would otherwise "relocate" there.
  local i=0
  while plutil -extract "$i" raw "$plist" >/dev/null 2>&1; do
    plutil -replace "$i.BundleIsRelocatable" -bool NO "$plist"
    plutil -replace "$i.BundleIsVersionChecked" -bool NO "$plist"
    i=$((i + 1))
  done
  pkgbuild --root "$STAGE/roots/$name" --component-plist "$plist" \
    --identifier "com.tulrich.pkg.EverythingEQ.$name" --version "$VERSION" \
    --install-location "$dest" "$STAGE/pkgs/$name.pkg"
}
component app /Applications
component au /Library/Audio/Plug-Ins/Components
component vst3 /Library/Audio/Plug-Ins/VST3
component clap /Library/Audio/Plug-Ins/CLAP

choice() {  # choice <name> <title> <description>
  cat <<EOF
  <choice id="$1" title="$2" description="$3">
    <pkg-ref id="com.tulrich.pkg.EverythingEQ.$1"/>
  </choice>
  <pkg-ref id="com.tulrich.pkg.EverythingEQ.$1" version="$VERSION" onConclusion="none">$1.pkg</pkg-ref>
EOF
}
cat > "$STAGE/distribution.xml" <<EOF
<?xml version="1.0" encoding="utf-8"?>
<installer-gui-script minSpecVersion="2">
  <title>Everything EQ $VERSION</title>
  <options customize="allow" require-scripts="false" hostArchitectures="arm64,x86_64"/>
  <domains enable_localSystem="true"/>
  <volume-check>
    <allowed-os-versions><os-version min="13.0"/></allowed-os-versions>
  </volume-check>
  <choices-outline>
    <line choice="app"/>
    <line choice="au"/>
    <line choice="vst3"/>
    <line choice="clap"/>
  </choices-outline>
$(choice app "App and Audio Unit v3" "The standalone app in /Applications, with the AUv3 inside it.")
$(choice au "Audio Unit (AUv2)" "For Logic Pro, GarageBand and other AU hosts.")
$(choice vst3 "VST3" "For VST3 hosts.")
$(choice clap "CLAP" "For CLAP hosts.")
</installer-gui-script>
EOF

DIST="$ROOT/dist"
PKG="$DIST/EverythingEQ-$VERSION.pkg"
mkdir -p "$DIST"
productbuild --distribution "$STAGE/distribution.xml" --package-path "$STAGE/pkgs" \
  --sign "$INST_ID" --timestamp "$PKG"

# --- Notarize ----------------------------------------------------------------
if [ "$NOTARIZE" = 1 ]; then
  echo "== Notarizing (usually a few minutes)"
  out="$(xcrun notarytool submit "$PKG" --keychain-profile "$PROFILE" --wait --output-format plist)"
  id="$(plutil -extract id raw - <<<"$out")"
  status="$(plutil -extract status raw - <<<"$out")"
  if [ "$status" != Accepted ]; then
    echo "Notarization $status ($id):" >&2
    xcrun notarytool log "$id" --keychain-profile "$PROFILE" >&2 || true
    exit 1
  fi
  xcrun stapler staple "$PKG"
  spctl --assess --type install -vv "$PKG"
fi
pkgutil --check-signature "$PKG" | sed -n '1,3p'
echo "== $PKG"
