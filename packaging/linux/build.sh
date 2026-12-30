#!/bin/bash
set -euo pipefail
source=${1:-/src}
out=${2:-/out}
version=$(sed -n 's/^priv const VERSION: str = "\(.*\)"$/\1/p' "$source/src/wire.blood")
arch=$(dpkg --print-architecture)
machine=$(uname -m)
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
stage="$work/stage"
home="$stage/usr/lib/infinitzoom"
name="infinitZoom-$version-linux-$machine"

cp -r "$source/src" "$source/native" "$source/assets" "$source/package.blood" "$source/package.lock" "$work/"
cd "$work"
# Without this Blood targets recent processors, and the app crashes at startup on older PCs.
export BLOOD_CPU="${BLOOD_CPU:-generic}"
blood build infinitzoom.main --release -o "$work/infinitZoom" </dev/null

mkdir -p "$home/fonts" "$home/licenses" "$home/terminal" "$stage/usr/bin" "$stage/usr/share/applications"
install -m 755 "$work/infinitZoom" "$home/infinitZoom"
install -m 644 "$(ldd "$work/infinitZoom" | awk '/libwgpu_native/ {print $3}')" "$home/libwgpu_native.so"
strip --strip-unneeded "$home/libwgpu_native.so"
patchelf --set-rpath '$ORIGIN' "$home/infinitZoom"
install -m 644 assets/fonts/* "$home/fonts/"
install -m 644 assets/terminal/* "$home/terminal/"
install -m 644 assets/licenses/* "$home/licenses/"
ln -s ../lib/infinitzoom/infinitZoom "$stage/usr/bin/infinitzoom"
install -m 644 "$source/packaging/linux/infinitzoom.desktop" "$stage/usr/share/applications/"
for size in 32 48 64 128 256 512; do
    folder="$stage/usr/share/icons/hicolor/${size}x${size}/apps"
    mkdir -p "$folder"
    convert assets/icon/icon.png -resize "${size}x${size}" "$folder/infinitzoom.png"
done

mkdir -p "$out" "$work/debian"
touch "$work/debian/control"
depends=$(dpkg-shlibdeps -O --ignore-missing-info -l"$home" "$home/infinitZoom" "$home/libwgpu_native.so" 2>/dev/null | sed -e 's/^shlibs:Depends=//' -e 's/libxcomposite1 ([^)]*)/libxcomposite1/')
mkdir -p "$stage/DEBIAN"
sed -e "s/@VERSION@/$version/" -e "s/@ARCH@/$arch/" -e "s/@SIZE@/$(du -sk "$stage/usr" | cut -f1)/" -e "s/@DEPENDS@/$depends/" "$source/packaging/linux/control" > "$stage/DEBIAN/control"
dpkg-deb --root-owner-group --build "$stage" "$out/infinitzoom_${version}_$arch.deb" >/dev/null
rm -r "$stage/DEBIAN"

rpmbuild -bb --quiet --target "$machine" --define "_topdir $work/rpm" --define "app_version $version" --define "staged $stage" "$source/packaging/linux/infinitzoom.spec"
cp "$work"/rpm/RPMS/*/*.rpm "$out/"

cp -r "$home" "$work/$name"
cp "$source/packaging/linux/infinitzoom.desktop" "$source/assets/icon/icon.png" "$work/$name/"
tar -C "$work" -czf "$out/$name.tar.gz" "$name"
ls -1 "$out"
