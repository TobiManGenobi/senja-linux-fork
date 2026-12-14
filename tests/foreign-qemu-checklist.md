# Checklist QEMU: aplikasi asing (`senja-foreign`)

> **Hasil eksekusi 2026-12-14 (QEMU, ISO mini + hook rcS sementara yang
> sudah di-revert):** boot ke desktop OK; mount loop-offset kernel OK
> (`LOOP-OFFSET-OK`, offset=193728); impor tar/AppImage/.deb OK (mode
> direct/namespace); run direct + namespace (glibc via symlink compat)
> OK sebagai user senja; export + offset OK; remove OK. Tereksekusi via
> skrip di SENJA_DATA karena shell serial/QEMU tidak bisa di-drive
> secara andal dari host. Langkah `spk install` dari repo jaringan dan
> regresi Flatpak tidak dijalankan (butuh repo live bertanda tangan).

Verifikasi manual di QEMU untuk `senja-foreign`
(AppImage/.tar.*; .deb lihat catatan di langkah 5).
Jalankan berurutan; semua perintah di dalam Senja dijalankan dari
terminal desktop. Syarat awal: ISO build terbaru (sudah berisi
`senja-foreign` + `export`), disk `SENJA_DATA` terpasang di `/mnt/data`
(tanpa itu `senja-foreign` menolak jalan), dan jaringan aktif untuk
`spk`.

## 1. Boot

- [ ] Di host: `make run` (BIOS) atau `make run-uefi` (UEFI) saja TIDAK
  cukup — target itu hanya memasang ISO (`-cdrom`, Makefile:74-79),
  tanpa disk data. Tambahkan disk data SENJA_DATA (ext4 berlabel
  `SENJA_DATA`, misalnya hasil `build/package.sh`):
  `-drive file=<senja-data.qcow2>,if=virtio,format=qcow2`
  pada perintah `qemu-system-x86_64` dari target tersebut. Disk
  itulah yang dipasang `rcS` di `/mnt/data` saat boot.
- [ ] Masuk Senja Desktop (sde di tty1); buka terminal.
- [ ] `mountpoint /mnt/data` → mencetak `/mnt/data is a mountpoint`.
- [ ] `senja-foreign list` → keluar 0 (awal kosong/tanpa output).

## 2. Dependensi

- [ ] `spk install glibc-compat bubblewrap squashfs-tools` → keluar 0.
- [ ] `for c in bwrap mksquashfs unsquashfs; do command -v $c; done`
  → ketiganya mencetak path. (`command -v a b c` sekaligus hanya
  mencetak argumen pertama di BusyBox ash — jangan dipakai.)
- [ ] `cat /usr/foreign/glibc/VERSION` → `2.36`.

## 3. Fixture statis: tar → import → export → import ulang AppImage

Di host Debian (butuh `gcc`), buat tar payload statis:

```sh
mkdir -p /tmp/hello-static/usr/bin
printf '#include <stdio.h>\nint main(void){puts("halo dari hello statis");return 0;}\n' > /tmp/hello-static/hello.c
gcc -static -O2 -o /tmp/hello-static/usr/bin/hello /tmp/hello-static/hello.c
file /tmp/hello-static/usr/bin/hello   # -> "statically linked"
tar -C /tmp/hello-static -cJf /tmp/hello-static.tar.xz usr
```

Salin tar ke guest, misalnya lewat http server host
(`(cd /tmp && python3 -m http.server 8000)` di host; gateway QEMU
user-net adalah `10.0.2.2`), lalu di terminal Senja:

- [ ] `cd /root && wget -O hello-static.tar.xz http://10.0.2.2:8000/hello-static.tar.xz`
  → berkas terunduh, `ls -l hello-static.tar.xz` tidak kosong.
  (Alternatif: salin dengan cara apa pun ke `/root`.)
- [ ] `senja-foreign import hello-static.tar.xz --id hello-static --entry usr/bin/hello`
  → mencetak `terpasang: hello-static (direct)`.
- [ ] `senja-foreign run hello-static` → mencetak `halo dari hello statis`.
- [ ] Runtime stub tersedia: `ls -l /usr/share/senja/appimage-runtime`
  (path bawaan; override env `SENJA_APPIMAGE_RUNTIME`) → berkas ada.
- [ ] `senja-foreign export hello-static hello-static.AppImage` → keluar 0;
  `ls -l hello-static.AppImage` ada dan tidak kosong.
- [ ] `senja-foreign import hello-static.AppImage --id hello-appimage`
  → mencetak `terpasang: hello-appimage (direct)`.
- [ ] `senja-foreign run hello-appimage` → mencetak `halo dari hello statis`.

## 4. Mount offset squashfs (atau fallback unsquashfs)

- [ ] Jalur mount berhasil: `mountpoint /mnt/data/foreign/mnt/hello-appimage`
  → mencetak `... is a mountpoint` (mount loop ber-offset berhasil),
  dan `senja-foreign run hello-appimage` tetap mencetak
  `halo dari hello statis` dari mount itu.
- [ ] Bila kernel menolak mount loop-offset saat import: cabang fallback
  memanggil `unsquashfs -quiet -offset <off> -dest …` (langkah 2):
  manifest memuat `kind=dir` (dan `offset=<off>` asli tercatat),
  berkas `.appimage` di store sudah dihapus, dan
  `senja-foreign run hello-appimage` tetap mencetak
  `halo dari hello statis` dari hasil ekstrak. (Bug `-offset` yang
  hilang sudah diperbaiki; verifikasi host dengan squashfs asli
  membuktikan jalur ini sebelum checklist ini ditulis.)

## 5. Payload glibc host (mode namespace): tar

Catatan .deb: `senja-foreign` butuh program `ar` untuk membongkar
.deb. BusyBox guest memakai `defconfig` yang mematikan `CONFIG_AR`;
`config/busybox.fragment` kini mengaktifkannya (`CONFIG_AR=y`, sama
seperti pin `CONFIG_MOUNTPOINT`/`CONFIG_FLOCK`), jadi impor .deb
seharusnya jalan di build terbaru — bila pesan `senja-foreign: ar
tidak ada (pasang binutils?)` muncul, fragment belum masuk build.
Mode namespace diuji lewat payload tar berisi biner yang sama:

Di host Debian, buat tar payload berisi biner glibc dinamis:

```sh
mkdir -p /tmp/hello-glibc/usr/bin
printf '#include <stdio.h>\nint main(void){puts("halo dari hello glibc");return 0;}\n' > /tmp/hello-glibc/hello.c
gcc -O2 -o /tmp/hello-glibc/usr/bin/hello-glibc /tmp/hello-glibc/hello.c
tar -C /tmp/hello-glibc -cJf /tmp/hello-glibc.tar.xz usr
```

Salin tar ke guest seperti pada langkah 3, lalu:

- [ ] `senja-foreign import hello-glibc.tar.xz --id hello-glibc --entry usr/bin/hello-glibc`
  → mencetak `terpasang: hello-glibc (namespace)`.
  (Bila `glibc-compat` belum terpasang/versinya kurang, impor
  namespace ditolak persis dengan misalnya
  `senja-foreign: glibc >= 2.34 dibutuhkan; tersedia tidak ada (pasang glibc-compat); tidak diimpor`
  — `tidak ada` diganti versi compat bila compat ada tetapi kurang.)
- [ ] `grep '^glibc=' /mnt/data/foreign/db/hello-glibc/manifest` →
  versi ≤ 2.36 (mis. `glibc=2.34`); `grep '^mode='` → `mode=namespace`;
  `grep '^offset='` → `offset=0` (payload dir).
- [ ] `senja-foreign run hello-glibc` → mencetak `halo dari hello glibc`.
- [ ] Grid aplikasi: tekan F4 (Aplikasi), entri `hello-glibc` ada dan
  bisa diklik tanpa dialog error; `grep '^Exec=' /usr/share/applications/senja-foreign-hello-glibc.desktop`
  → `Exec=senja-foreign run hello-glibc`.
- [ ] Reboot (menu desktop atau `reboot` di terminal); setelah boot:
  `senja-foreign list` masih memuat `hello-static`, `hello-appimage`,
  `hello-glibc`; `ls /usr/share/applications/senja-foreign-*.desktop`
  memuat ketiga entri (regenerasi boot oleh `senja-foreign boot`).
- [ ] `senja-foreign remove hello-glibc` → mencetak `dihapus: hello-glibc`;
  `senja-foreign list` tidak lagi memuatnya;
  `/mnt/data/foreign/payload/hello-glibc` dan
  `/usr/share/applications/senja-foreign-hello-glibc.desktop` sudah tidak ada.

## 6. Regresi

- [ ] Flatpak tetap jalan: `flatpak list` memuat satu aplikasi; luncurkan
  dari grid Aplikasi (atau `senja-app <id-flatpak>`) → jendela aplikasi terbuka.
  Bila belum ada: `spk install flatpak xwayland` lalu
  `flatpak install flathub org.chromium.Chromium`.
- [ ] `spk update && spk install htop` → keluar 0; `spk list | grep htop`
  ada; jalankan `htop` → antarmuka terminalnya terbuka.
- [ ] Repo spk tidak tersentuh impor asing: `spk list` tetap normal dan
  tidak ada entri `hello-*` di dalamnya.
