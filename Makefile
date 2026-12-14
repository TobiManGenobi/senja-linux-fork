# Senja Linux - perintah build dari host (macOS / Linux) via Docker.
#
#   make            build ISO lengkap  -> out/senja-*.iso
#   make run        jalankan ISO di QEMU (BIOS)
#   make run-uefi   jalankan ISO di QEMU (UEFI)
#   make desktop    build ulang desktop + ISO saja (cepat)
#   make drivers    build ulang modul GPU + firmware (drivers.sqfs) + ISO
#   make toolchain  cross-compiler GCC untuk paket spk
#   make pkg P="git vim"   bangun paket tertentu (+ dependensinya) -> out/packages/
#   make packages   bangun semua paket di ports/
#   make publish-packages  unggah repo paket ke server
#   make publish-update    unggah pembaruan sistem (senja-update) ke server
#   make shell      masuk ke container build
#   make clean      hapus hasil build (cache unduhan tetap disimpan)

IMAGE   := senja-builder
VOLUME  := senja-work
DOCKER  ?= docker
RUNARGS := --rm --platform linux/amd64 -v $(CURDIR):/src -v $(VOLUME):/work
ISO      = $(firstword $(wildcard out/senja-*-x86_64.iso))

.PHONY: all image iso desktop drivers toolchain pkg packages publish-packages publish-update website-sums shell run run-uefi clean distclean

all: iso

image:
	$(DOCKER) build --platform linux/amd64 -t $(IMAGE) build

iso: image
	$(DOCKER) run $(RUNARGS) $(IMAGE) bash /src/build/build.sh all

desktop: image
	$(DOCKER) run $(RUNARGS) $(IMAGE) bash /src/build/build.sh desktop tools rootfs kernel iso

drivers: image
	$(DOCKER) run $(RUNARGS) $(IMAGE) bash /src/build/build.sh kernel drivers iso

toolchain: image
	$(DOCKER) run $(RUNARGS) $(IMAGE) bash /src/build/ports.sh toolchain

pkg: image
	$(DOCKER) run $(RUNARGS) $(IMAGE) bash -c 'bash /src/build/ports.sh build $(P) && rsync -a --delete /work/repo/x86_64/ /src/out/packages/'

packages: image
	$(DOCKER) run $(RUNARGS) $(IMAGE) bash -c 'bash /src/build/ports.sh all && rsync -a --delete /work/repo/x86_64/ /src/out/packages/'

# unggahan besar lewat jaringan yang bisa putus: sisa unggahan disimpan di folder tersembunyi
# (bukan di nama berkas asli) dan dilanjutkan pada percobaan berikutnya
RSYNC = rsync -az --partial-dir=.rsync-partial -e 'ssh -o ServerAliveInterval=15 -o ServerAliveCountMax=8'
PKG_DEST ?= bee.project:/var/www/senja-linux.online/packages/x86_64/
publish-packages:   # paket dulu, INDEX terakhir, berkas lama dihapus paling akhir
	ssh bee.project mkdir -p /var/www/senja-linux.online/packages/x86_64
	$(RSYNC) --exclude 'INDEX*' out/packages/ $(PKG_DEST)
	$(RSYNC) out/packages/INDEX out/packages/INDEX.sig $(PKG_DEST)
	$(RSYNC) --delete out/packages/ $(PKG_DEST)

UPD_DEST ?= bee.project:/var/www/senja-linux.online/downloads/update/
publish-update:     # senja-update: berkas dulu, manifest terakhir, versi lama dihapus paling akhir
	test -f out/release/update/manifest.sig
	ssh bee.project mkdir -p /var/www/senja-linux.online/downloads/update
	$(RSYNC) --exclude 'manifest*' out/release/update/ $(UPD_DEST)
	$(RSYNC) out/release/update/manifest out/release/update/manifest.sig $(UPD_DEST)
	$(RSYNC) --delete out/release/update/ $(UPD_DEST)

stage-%: image
	$(DOCKER) run $(RUNARGS) $(IMAGE) bash /src/build/build.sh $*

shell: image
	$(DOCKER) run -it $(RUNARGS) $(IMAGE) bash

QEMU_COMMON = -m 2048 -smp 2 -cpu max -vga std -device qemu-xhci -device usb-tablet \
              -netdev user,id=n0 -device virtio-net-pci,netdev=n0

run:
	qemu-system-x86_64 $(QEMU_COMMON) -cdrom $(ISO) -boot d

run-uefi:
	qemu-system-x86_64 $(QEMU_COMMON) -cdrom $(ISO) -boot d \
	  -bios $$(for f in /usr/share/OVMF/OVMF_CODE_4M.fd $$(dirname $$(dirname $$(command -v qemu-system-x86_64)))/share/qemu/edk2-x86_64-code.fd; do [ -f "$$f" ] && { echo $$f; break; }; done)

clean:
	$(DOCKER) run $(RUNARGS) $(IMAGE) bash /src/build/build.sh clean

distclean:
	-$(DOCKER) volume rm $(VOLUME)

website-sums:       # salin SHA256SUMS rilis terakhir ke halaman Download
	python3 -c 'import re,sys; p="website/index.html"; s=open(p).read(); sums=open("out/release/SHA256SUMS").read().strip(); \
	  n=re.sub(r"(<a href=\"downloads/SHA256SUMS\">SHA256SUMS</a>\s*<pre>)[^<]*(</pre>)", lambda m: m.group(1)+sums+m.group(2), s); \
	  sys.exit("pola tidak ditemukan") if n==s and sums not in s else open(p,"w").write(n)'
