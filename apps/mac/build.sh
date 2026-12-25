#!/usr/bin/env bash
# Build "dist/Knowledge Compiler.app": the interface, the C++ engine, and the
# helper for long jobs. With --install, also copy it to ~/Applications.
set -euo pipefail
cd "$(dirname "$0")"
mac=$PWD
root=$(cd ../.. && pwd)

install=false
for option in "$@"; do
  case $option in
    --install) install=true ;;
    *) echo "usage: ./build.sh [--install]" >&2; exit 2 ;;
  esac
done

export VCPKG_ROOT=${VCPKG_ROOT:-$HOME/.local/share/knowledge-compiler/vcpkg}
[[ -f $VCPKG_ROOT/scripts/buildsystems/vcpkg.cmake ]] || {
  echo "vcpkg isn't at $VCPKG_ROOT. Set VCPKG_ROOT to its folder." >&2; exit 1; }

echo "Building the engine"
# In a subshell without SDKROOT: the C++ side uses the compiler's own SDK.
(unset SDKROOT; cd "$root"
 cmake --preset release >/dev/null
 cmake --build --preset release --target kc_service kc-worker)

echo "Building the interface"
source ./env.sh
swift build -c release
products=$(swift build -c release --show-bin-path)

# Assemble beside the old app and swap at the end, so a failed build never
# leaves half an app in dist/.
mkdir -p dist
staging=$(mktemp -d "$mac/dist/.build.XXXXXX")
trap 'rm -rf "$staging"' EXIT
app="$staging/Knowledge Compiler.app"
contents="$app/Contents"
mkdir -p "$contents"/{MacOS,Frameworks,Helpers,Resources}
cp "$products/KnowledgeCompiler" "$contents/MacOS/"
cp "$root/build/release/libs/service/libkc_service.dylib" "$contents/Frameworks/"
cp "$root/build/release/apps/worker/kc-worker" "$contents/Helpers/"
# SwiftPM keeps fonts, including SwiftMath's, in bundles that its generated
# code looks for in Contents/Resources.
for bundle in "$products"/*.bundle; do cp -R "$bundle" "$contents/Resources/"; done
[[ -d $contents/Resources/SwiftMath_SwiftMath.bundle ]] || { echo "SwiftMath's fonts are missing" >&2; exit 1; }
cp -R "$root/migrations" "$contents/Resources/migrations"
[[ ! -f Resources/AppIcon.icns ]] || cp Resources/AppIcon.icns "$contents/Resources/"

version=$(sed -nE 's/^[[:space:]]*VERSION ([0-9][0-9.]*).*/\1/p' "$root/CMakeLists.txt" | head -1)
cat > "$contents/Info.plist" <<PLIST
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<dict>
  <key>CFBundleIdentifier</key><string>com.dmace.knowledge-compiler</string>
  <key>CFBundleName</key><string>Knowledge Compiler</string>
  <key>CFBundleDisplayName</key><string>Knowledge Compiler</string>
  <key>CFBundleExecutable</key><string>KnowledgeCompiler</string>
  <key>CFBundleIconFile</key><string>AppIcon</string>
  <key>CFBundlePackageType</key><string>APPL</string>
  <key>CFBundleInfoDictionaryVersion</key><string>6.0</string>
  <key>CFBundleDevelopmentRegion</key><string>en</string>
  <key>CFBundleShortVersionString</key><string>${version:-0.1.0}</string>
  <key>CFBundleVersion</key><string>${version:-0.1.0}</string>
  <key>LSMinimumSystemVersion</key><string>15.0</string>
  <key>LSApplicationCategoryType</key><string>public.app-category.education</string>
  <key>NSHighResolutionCapable</key><true/>
  <key>NSPrincipalClass</key><string>NSApplication</string>
  <key>CFBundleDocumentTypes</key>
  <array>
    <dict>
      <key>CFBundleTypeName</key><string>Notes</string>
      <key>CFBundleTypeRole</key><string>Viewer</string>
      <!-- Never take over as the default app for these files. -->
      <key>LSHandlerRank</key><string>Alternate</string>
      <key>LSItemContentTypes</key>
      <array>
        <string>com.adobe.pdf</string>
        <string>net.daringfireball.markdown</string>
        <string>public.plain-text</string>
      </array>
    </dict>
  </array>
</dict>
</plist>
PLIST
plutil -lint -s "$contents/Info.plist"

# Ad-hoc signatures, inner code first: enough for this Mac only.
codesign --force --sign - "$contents/Frameworks/libkc_service.dylib"
codesign --force --sign - "$contents/Helpers/kc-worker"
codesign --force --sign - "$app"
codesign --verify --deep --strict "$app"

finished="$mac/dist/Knowledge Compiler.app"
rm -rf "$finished"
mv "$app" "$finished"
echo "Built $finished"

if $install; then
  target="$HOME/Applications/Knowledge Compiler.app"
  mkdir -p "$HOME/Applications"
  # Copy fully before replacing, so an interrupted copy keeps the old app.
  rm -rf "$target.new"
  ditto "$finished" "$target.new"
  rm -rf "$target"
  mv "$target.new" "$target"
  echo "Installed $target"
fi
