#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
app="dist/infinitZoom.app"
icons="build/icon.iconset"
version=$(sed -n 's/^priv const VERSION: str = "\(.*\)"$/\1/p' src/wire.blood)
image="dist/infinitZoom-$version-mac.dmg"
signer="${SIGN_IDENTITY:--}"
mkdir -p build dist "$icons"
for arch in arm64 x64; do
    blood build infinitzoom.main --release --target "macos-$arch" -o "build/infinitzoom-$arch" </dev/null
done
lipo -create build/infinitzoom-arm64 build/infinitzoom-x64 -output build/infinitzoom-release
/bin/rm -rf "$app"
mkdir -p "$app/Contents/MacOS" "$app/Contents/Resources/fonts" "$app/Contents/Resources/licenses" "$app/Contents/Resources/terminal"
cp build/infinitzoom-release "$app/Contents/MacOS/infinitZoom"
cp assets/fonts/* "$app/Contents/Resources/fonts/"
cp assets/terminal/* "$app/Contents/Resources/terminal/"
cp assets/licenses/* "$app/Contents/Resources/licenses/"
cp packaging/macos/Credits.html "$app/Contents/Resources/"
for size in 16 32 128 256 512; do
    sips -z "$size" "$size" assets/icon/icon.png --out "$icons/icon_${size}x${size}.png" >/dev/null
    sips -z "$((size * 2))" "$((size * 2))" assets/icon/icon.png --out "$icons/icon_${size}x${size}@2x.png" >/dev/null
done
iconutil -c icns "$icons" -o "$app/Contents/Resources/infinitZoom.icns"
cat > "$app/Contents/Info.plist" <<PLIST
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<dict>
    <key>CFBundleName</key><string>infinitZoom</string>
    <key>CFBundleDisplayName</key><string>infinitZoom</string>
    <key>CFBundleIdentifier</key><string>com.eligapris.infinitzoom</string>
    <key>CFBundleExecutable</key><string>infinitZoom</string>
    <key>CFBundleIconFile</key><string>infinitZoom</string>
    <key>CFBundlePackageType</key><string>APPL</string>
    <key>CFBundleShortVersionString</key><string>$version</string>
    <key>CFBundleVersion</key><string>$version</string>
    <key>LSApplicationCategoryType</key><string>public.app-category.education</string>
    <key>LSMinimumSystemVersion</key><string>15.0</string>
    <key>NSHighResolutionCapable</key><true/>
    <key>NSCameraUsageDescription</key><string>Your camera appears on the board and in your recordings when you turn it on.</string>
    <key>NSMicrophoneUsageDescription</key><string>Your voice is recorded with your lesson when the microphone is on.</string>
    <key>NSSpeechRecognitionUsageDescription</key><string>Your recorded voice is turned into captions on this Mac.</string>
    <key>NSAppTransportSecurity</key>
    <dict><key>NSAllowsArbitraryLoadsInWebContent</key><true/></dict>
</dict>
</plist>
PLIST
if [ "$signer" = "-" ]; then
    codesign --force --sign - "$app"
else
    codesign --force --options runtime --timestamp --entitlements packaging/macos/infinitZoom.entitlements --sign "$signer" "$app"
fi
folder=$(mktemp -d)
trap '/bin/rm -rf "$folder"' EXIT
ditto "$app" "$folder/infinitZoom.app"
ln -s /Applications "$folder/Applications"
hdiutil create -quiet -ov -volname infinitZoom -srcfolder "$folder" -format UDZO "$image"
if [ "$signer" != "-" ]; then codesign --force --timestamp --sign "$signer" "$image"; fi
if [ -n "${NOTARY_PROFILE:-}" ]; then
    xcrun notarytool submit "$image" --keychain-profile "$NOTARY_PROFILE" --wait
    xcrun stapler staple "$image"
fi
echo "$app"
echo "$image"
