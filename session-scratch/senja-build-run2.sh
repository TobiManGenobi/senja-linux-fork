#!/bin/sh
set -e
cd /home/tobiasmagnegraneberg/Projects/senja-linux
PODMAN="podman --root /home/tobiasmagnegraneberg/podman-root"
export TMPDIR=/home/tobiasmagnegraneberg/podman-tmp
echo "=== stages build $(date) ==="
$PODMAN run --rm -v "$PWD:/src" -v senja-work:/work -w /src senja-builder bash /src/build/build.sh fetch musl busybox fonts desktop tools wifi devtools rootfs kernel iso
echo "=== BUILD-DONE $(date) ==="
ls -la out/
