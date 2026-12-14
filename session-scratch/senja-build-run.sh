#!/bin/sh
set -e
cd /home/tobiasmagnegraneberg/Projects/senja-linux
PODMAN="podman --root /home/tobiasmagnegraneberg/podman-root --runroot /run/podman-run"
echo "=== image build $(date) ==="
$PODMAN build --platform linux/amd64 -t senja-builder build
echo "=== stages build $(date) ==="
$PODMAN run --rm --platform linux/amd64 -v "$PWD:/src" -v senja-work:/work senja-builder bash /src/build/build.sh fetch musl busybox fonts desktop tools wifi rootfs kernel iso
echo "=== BUILD-DONE $(date) ==="
ls -la out/
