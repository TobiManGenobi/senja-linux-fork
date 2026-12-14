#!/bin/bash
# mkupdate.sh DIR - paket pembaruan sistem untuk senja-update dari hasil build terakhir:
#   vmlinuz-BUILD (kernel + initramfs), drivers-BUILD.sqfs (modul + firmware),
#   manifest (versi, build, ukuran, SHA-256) dan manifest.sig (ed25519, kunci repo spk).
# Diunggah ke /downloads/update/ dengan: make publish-update
set -euo pipefail
SRC=/src W=/work
. "$SRC/build/versions.sh"
U=${1:?pakai: mkupdate.sh DIR}
rm -rf "$U"; mkdir -p "$U"
BUILD=$(sed -n 's/^BUILD_ID=//p' "$W/rootfs/etc/os-release")
[ -n "$BUILD" ] || { echo "BUILD_ID tidak ada di os-release" >&2; exit 1; }
cp "$W/vmlinuz" "$U/vmlinuz-$BUILD"
cp "$W/drivers.sqfs" "$U/drivers-$BUILD.sqfs"
{   echo "version $DISTRO_VERSION"
    echo "build $BUILD"
    echo "epoch $(date -u +%s)"
    for k in kernel:vmlinuz-$BUILD drivers:drivers-$BUILD.sqfs; do
        f=${k#*:}; echo "${k%%:*} $f $(stat -c %s "$U/$f") $(sha256sum "$U/$f" | cut -d' ' -f1)"
    done
} > "$U/manifest"
if [ -f "$SRC/.keys/spk.key" ]; then
    openssl pkeyutl -sign -inkey "$SRC/.keys/spk.key" -rawin -in "$U/manifest" -out "$U/manifest.sig"
else
    echo "ERROR: .keys/spk.key tidak ada - manifest pembaruan tidak ditandatangani" >&2
    exit 1
fi
cat "$U/manifest"
