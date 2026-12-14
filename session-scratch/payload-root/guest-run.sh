#!/bin/sh
echo GUEST-SCRIPT-START
# mount payload disk and locate fixtures
mkdir -p /mnt/payload
for d in /dev/vd* /dev/sd*; do [ "$(blkid -s LABEL -o value $d 2>/dev/null)" = SENJA_PAYLOAD ] && mount $d /mnt/payload && break; done
ls /mnt/payload
mount | grep -E 'data|payload'
# Phase 0.1 money test: kernel loop mount with offset on a real AppImage
mkdir -p /tmp/t1
senja-elfprobe offset /mnt/payload/hello.AppImage
OFF=$(senja-elfprobe offset /mnt/payload/hello.AppImage | cut -d= -f2); mount -t squashfs -o ro,loop,nosuid,nodev,offset=$OFF /mnt/payload/hello.AppImage /tmp/t1 && ls /tmp/t1 && umount /tmp/t1 && echo LOOP-OFFSET-OK
# static tar import + run (dir payload, direct mode)
senja-foreign import /mnt/payload/hello-static.tar.xz
senja-foreign list
senja-foreign run hello-static
# AppImage import (loop mount inside senja-foreign) + run
senja-foreign import /mnt/payload/hello.AppImage --id helloapp
senja-foreign run helloapp
# stage glibc compat + bubblewrap from payload disk
mkdir -p /usr/foreign && cp -a /mnt/payload/glibc-compat /usr/foreign/glibc && cp -a /mnt/payload/glibc-extra/. /usr/foreign/glibc/lib/x86_64-linux-gnu/ && cp /mnt/payload/bw-real /usr/bin/bwrap-real && chmod +x /usr/bin/bwrap-real && printf '#!/bin/sh\nexec /usr/foreign/glibc/lib64/ld-linux-x86-64.so.2 --library-path /usr/foreign/glibc/lib/x86_64-linux-gnu /usr/bin/bwrap-real "$@"\n' > /usr/bin/bwrap && chmod +x /usr/bin/bwrap && ls /usr/foreign/glibc && bwrap --version
# host-glibc deb import (namespace mode) + run under bwrap
senja-foreign import /mnt/payload/hello-glibc.deb
senja-foreign run hello-glibc
# export a portable bundle and verify offset
senja-foreign export hello-static /mnt/data/hello-static.AppImage && senja-elfprobe offset /mnt/data/hello-static.AppImage
senja-foreign export hello-glibc /mnt/data/hello-glibc.AppImage --bundle-glibc && ls -la /mnt/data/*.AppImage
# remove + list
senja-foreign remove hello-static
senja-foreign list
echo GUEST-SCRIPT-DONE
