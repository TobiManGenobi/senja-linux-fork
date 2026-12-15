# Senja Linux

Distro Linux kecil dan ringan dengan desktop modern buatan sendiri, ditujukan
untuk **coding**. Tidak diturunkan dari distro mana pun: seluruh isi sistem
dibangun dari source upstream.

- Website & download ISO: https://senja-linux.online
- Source: https://github.com/ahyo/senja-linux

| Komponen        | Asal                                   |
|-----------------|----------------------------------------|
| Kernel          | Linux 6.18 LTS (kernel.org), konfigurasi sendiri, tanpa modul |
| libc            | musl 1.2.6                             |
| Userland        | BusyBox 1.37 (statis)                  |
| Desktop         | **Senja Desktop** (`desktop/`, ditulis dari nol dalam C dengan modul Rust di `tools-rs/`) |
| Tool coding     | TinyCC, GNU make, Lua 5.4, MicroPython |
| Font            | Inter + JetBrains Mono (OFL), di-subset |
| Bootloader      | ISOLINUX (BIOS) + EFI stub kernel (UEFI) |

Seluruh sistem (kernel + root filesystem) dikemas jadi **satu berkas kernel**
dengan initramfs tertanam. Sistem berjalan sepenuhnya dari RAM.

## Senja Desktop

Desktop menggambar langsung ke framebuffer Linux (`/dev/fb0`) atau KMS dan
membaca input lewat evdev. Tidak memakai X11 atau toolkit apa pun. Satu
binary statis ±500 KB berisi:

- **Window manager + compositor**: sudut membulat, bayangan lembut, tombol
  tutup/minimalkan/perbesar, geser & ubah ukuran, minimize ke dock
- **Mode lajur bergulir** (ala niri): jendela biasa tersusun dalam
  kolom-kolom horizontal yang bisa melampaui tepi layar. Aktifkan lewat
  Super+F8 atau **Pengaturan > Jendela > Mode tata letak** (Bebas/Lajur).
  Super+Panah kiri/kanan atau Super+H/L berpindah kolom, varian Ctrl-nya
  memindahkan jendela aktif; Super+J/K berpindah jendela dalam satu
  kolom; Super+R mengganti lebar kolom (Penuh, 2/3, 1/2); Super+C
  menengahkan kolom fokus; Super+scroll melangkah antar-kolom.
  Menyeret jendela yang ter-lajur keluar dari lajurnya membuatnya
  mengambang bebas; jendela yang diperbesar tetap di lajurnya selebar
  penuh.
- **Menu bar** di atas: menu aplikasi, jam, status jaringan/baterai
- **Dock** dengan efek perbesaran, tooltip, dan indikator aplikasi berjalan
- **Pencarian** (Alt+Spasi): aplikasi, berkas, kalkulator, jalankan perintah
- **Aplikasi** (F4 atau ikon kisi di dock): semua aplikasi terpasang dalam satu
  layar, yaitu aplikasi Senja, aplikasi Flatpak, dan program terminal seperti
  Python, Lua, vim, dan htop. Ketik untuk menyaring, Enter atau klik untuk membuka
- **Pengalih jendela** Alt+Tab
- **Compositor Wayland** (libwayland-server): aplikasi Wayland (GTK, Qt,
  Electron, Chromium, Firefox) tampil sebagai jendela Senja biasa, ikut dock,
  Alt+Tab, dan menu bar. Bingkai dari Senja lewat xdg-decoration, atau
  dekorasi milik aplikasi (CSD). Termasuk popup/menu, subsurface, kursor
  aplikasi, keyboard xkb, dan clipboard yang menyatu dengan clipboard Senja.
  Socket: `$XDG_RUNTIME_DIR/wayland-0`.
- **Window manager X11** untuk Xwayland (`spk install xwayland`): aplikasi
  lama yang hanya bisa X11 juga mendapat bingkai Senja, dock, Alt+Tab, menu
  dan tooltip X, geser/ubah ukuran/perbesar, dan clipboard bersama. Xwayland
  baru dinyalakan saat aplikasi X pertama dibuka (`DISPLAY=:0`) dan berjalan
  sebagai user `senja`, bukan root.
- Aplikasi:
  - **Terminal**: emulator xterm-256color + truecolor, scrollback, alt-screen
  - **Kode**: editor dengan syntax highlighting (C/C++, Python, JS/TS, Go,
    Rust, Lua, Shell, Makefile, Markdown), undo/redo, cari, auto-indent,
    kurung otomatis, toggle komentar, dan **F5 untuk menjalankan** kode
  - **Berkas**: pengelola berkas
  - **Monitor Aktivitas**: grafik CPU, memori, daftar proses
  - **Pengaturan**: mode terang/gelap, 4 wallpaper, dock, zona waktu
- Mode terang & gelap, skala otomatis untuk layar HiDPI
- Touchpad: tap-to-click dan scroll dua jari

Ikon dan wallpaper digambar secara prosedural, jadi tidak ada berkas gambar
sama sekali.

## Struktur

```
Makefile              perintah build dari host
build/Dockerfile      build host (hanya compiler & tool, tidak ikut ke distro)
build/build.sh        seluruh langkah build (fetch, musl, busybox, kernel, iso)
build/versions.sh     versi semua komponen upstream
config/               fragment konfigurasi kernel & BusyBox
rootfs/               berkas konfigurasi sistem (init, jaringan, profil)
desktop/              source Senja Desktop
iso/                  konfigurasi bootloader
build/ports.sh        toolchain GCC (musl) + pembangun paket spk
ports/NAMA/build      resep paket spk
tools/                versi C lama alat sistem (pembanding) + klien uji Wayland/X11
tools-rs/             alat sistem dalam Rust (senja-mkgpt, senja-efiboot, senja-kexec,
                      spk-verify, senja-audio) dan modul Senja Desktop yang sudah
                      dipindah ke Rust (senja-mixer menggantikan desktop/src/mixer.c)
rootfs/usr/bin/spk    pengelola paket
```

## Build

Butuh Docker (di macOS bisa memakai colima). Build pertama memakan waktu
cukup lama karena mengompilasi kernel.

```sh
git clone https://github.com/ahyo/senja-linux.git
cd senja-linux
make            # hasil: out/senja-0.1-x86_64.iso (+ -mini.iso, + -dev.iso bila paket sudah dibangun)
make run        # coba di QEMU (BIOS)
make run-uefi   # coba di QEMU (UEFI)
make desktop    # build ulang desktop + ISO saja (cepat)
make drivers    # build ulang modul GPU/audio/Wi-Fi + firmware + ISO
```

Untuk menulis ke flashdisk:

```sh
sudo dd if=out/senja-0.1-x86_64.iso of=/dev/sdX bs=4M conv=fsync
```

ISO bersifat hybrid, jadi bisa di-boot dari CD maupun USB, di mode BIOS
ataupun UEFI.

### Memasang ke disk PC (tanpa flashdisk)

Boot dari flashdisk Senja, lalu jalankan `senja-install` di terminal (atau
menu Senja > Pasang ke Disk). Pilih disk, lalu ketik namanya untuk konfirmasi.

- **Seluruh isi disk yang dipilih dihapus.** Disk dibagi menjadi dua partisi
  GPT, yaitu `SENJA_BOOT` (512 MB FAT32, berisi kernel Senja sebagai
  `\EFI\BOOT\BOOTX64.EFI` dan paket driver) dan `SENJA_DATA` (ext4, sisa disk).
- Isi SENJA_DATA yang sedang dipakai bisa ikut disalin.
- Disk hasil instalasi menyala lewat **UEFI**, dan Secure Boot harus dimatikan.
  PC lama yang hanya punya BIOS tetap memakai flashdisk.
- `SENJA_DATA` diperiksa `e2fsck` setiap boot. Bila ada beberapa partisi
  SENJA_DATA, dipilih yang satu disk dengan sistemnya.
- Pembaruan selanjutnya memakai `senja-update`.
- `senja-install --list` menampilkan disk yang bisa dipakai tanpa mengubah apa pun.

#### Berdampingan dengan Windows (dual-boot)

Bila disk yang dipilih berisi Windows (UEFI/GPT), `senja-install` menawarkan
pemasangan di samping Windows (`senja-install --beside /dev/X`):

1. Di Windows, buka **Disk Management**, klik kanan **C:** > **Shrink Volume**,
   lalu biarkan ruang hasilnya *Unallocated*. Minimal 4 GB, disarankan 30 GB
   atau lebih. Senja tidak pernah mengubah ukuran partisi NTFS.
2. Boot flashdisk Senja **dalam mode UEFI**, lalu jalankan `senja-install`.
   - Partisi `SENJA_DATA` dibuat di ruang kosong itu (`senja-mkgpt --add`).
     Tabel GPT utama dan cadangan diperiksa CRC-nya dulu, dan salinan tabel
     lama disimpan di `SENJA_DATA/system/base/`.
   - Kernel Senja disalin ke partisi UEFI Windows sebagai `\EFI\senja\senja.efi`,
     dan paket driver disimpan di `SENJA_DATA/system/base/drivers.sqfs`.
   - Entri "Senja Linux" ditambahkan ke menu boot UEFI (NVRAM) lewat
     `senja-efiboot`. Anda memilih sistem bawaan; Windows yang disarankan.
3. Partisi Windows dan Windows Boot Manager tidak diubah sama sekali.
   Senja tidak memakai bootloader sendiri.

Cara berpindah sistem:

- **Windows ke Senja:** pilih "Senja Linux" di menu boot PC (F12/F11/F8/Esc),
  atau di Windows buka Settings > System > Recovery > Advanced startup > Use a
  device > Senja Linux.
- **Senja ke Windows:** menu Senja > **Mulai Ulang ke Windows**. Ini hanya
  berlaku untuk boot berikutnya (UEFI `BootNext`); urutan boot tidak berubah.

**BitLocker:** Senja butuh Secure Boot dimatikan. Pada Windows yang memakai
BitLocker, perubahan itu membuat Windows meminta **kunci pemulihan** (48 angka).
Simpan kuncinya dulu (https://aka.ms/myrecoverykey), atau pilih *Suspend
protection* di Windows sebelum mengubah pengaturan BIOS. `senja-install`
mendeteksi partisi BitLocker dan meminta konfirmasi.

## Hardware & GPU

`make` menghasilkan tiga ISO:

| ISO | Isi | Untuk |
|-----|-----|-------|
| `senja-0.1-x86_64.iso` | sistem + paket driver `/senja/drivers.sqfs` | PC & laptop |
| `senja-0.1-x86_64-mini.iso` | sistem saja | VM & paket portable |
| `senja-0.1-x86_64-dev.iso` | seperti ISO utama + paket programmer siap pakai | langsung kerja setelah install |

ISO **dev** membawa paket spk di `/senja/pkgs` (daftar: `DEV_PKGS` di
`build/versions.sh`, beserta dependensinya): git, curl, Node.js, Python,
vim, nano, tmux, htop, llama.cpp, WordCraft, GridCraft, wordcraft-cli,
Flatpak dan Xwayland. Paket itu aktif langsung dari ISO (`spk list` menandainya
"bawaan ISO") dan disalin `senja-install` ke `SENJA_DATA`, jadi setelah
install semuanya sudah terpasang dan bisa diperbarui dengan `spk upgrade`.
VSCodium tidak ada di ISO (lihat [VS Code](#vs-code-vscodium)).

Paket driver berisi modul kernel GPU (i915, xe, amdgpu, radeon, nouveau),
audio (HDA Intel + codec Realtek/Conexant/Cirrus/HDMI, USB audio), dan Wi-Fi
(Intel iwlwifi, Realtek rtw88/rtw89/rtlwifi/rtl8xxxu, MediaTek mt76,
Qualcomm ath9k/10k/11k/12k, Ralink rt2800usb), dan **hanya** firmware yang
diminta modul itu (diambil dari tag
linux-firmware di `build/versions.sh`, lihat `build/pick-firmware.py`).
Saat boot `rcS` mencari media Senja, memasang paket itu, lalu memuat driver
untuk setiap perangkat PCI/USB yang belum punya driver (`senja-modload`).
Senja Desktop kemudian memakai DRM/KMS dengan page flip + vsync; bila tidak
ada DRM, kembali ke `/dev/fb0`.

`senja-hw` menampilkan hardware dan driver yang dipakai.

### Suara

Saat boot `senja-audio init` memilih kartu suara utama (analog, bukan HDMI),
menyalakan keluarannya, dan mengatur volume 70%. Tombol volume/mute di
keyboard dan ikon speaker di bar atas (klik = bisu, scroll = volume) bekerja
langsung tanpa alsa-lib.

```sh
senja-audio            # kartu + volume
senja-audio 50         # atau +5 / -5 / mute / unmute
senja-audio test       # nada uji
spk install alsa-utils # alsamixer, aplay, amixer
```

### Wi-Fi

`wpa_supplicant` (WPA2, WPA3/SAE, OWE, enterprise PEAP/TTLS) dan `iw`
ada di paket driver ISO lengkap. Klik ikon jaringan di bar atas, atau dari terminal:

```sh
senja-wifi             # status
senja-wifi scan
senja-wifi connect "Nama Wi-Fi"     # ditanya sandinya
senja-wifi list | forget NAMA | off
```

Jaringan yang tersimpan (di `~/.config/senja/wifi.conf`, ikut tersimpan di
`SENJA_DATA`) tersambung otomatis saat boot.

## Paket (spk)

`spk` memasang software tambahan dari https://senja-linux.online/packages/:

```sh
spk update                 # daftar paket terbaru
spk search python
spk install git nodejs python vim
spk list | spk remove NAMA | spk upgrade
```

- Paket berupa image **squashfs** (`.spk`). Memasang = mount read-only di
  `/run/spk/NAMA` lalu membuat symlink ke `/usr`, `/etc`, dst. Tidak ada yang
  diekstrak ke RAM, jadi cocok untuk sistem live.
- `INDEX` repo ditandatangani **ed25519** (kunci publik di `/etc/spk/senja.pub`)
  dan setiap paket diperiksa SHA-256-nya.
- Dengan partisi `SENJA_DATA`, paket disimpan di sana dan otomatis terpasang
  lagi setiap boot. Tanpa partisi itu paket hilang saat dimatikan.
- `pip` dan `npm -g` memasang ke `~/.local` (sudah ada di `PATH`).

### Dokumen kantor: WordCraft & GridCraft

```sh
spk install wordcraft gridcraft     # sudah terpasang di ISO dev
```

[WordCraft](https://github.com/storytold/wordcraft) (pengolah kata: docx, odt,
pdf) dan [GridCraft](https://github.com/storytold/gridcraft) (spreadsheet:
xlsx, ods, csv), keduanya Apache-2.0 dan ditulis dalam Rust, dibangun dari
source. Jendelanya digambar wgpu lewat OpenGL ES dari Mesa (driver softpipe,
render di CPU) dan tampil sebagai aplikasi Wayland di Senja Desktop.

### Dokumen kantor dari terminal

```sh
spk install wordcraft-cli
wordcraft-cli convert laporan.docx laporan.pdf   # juga odt, rtf, html, md, txt, png
wordcraft-cli text laporan.docx                  # isi teks saja
wordcraft-cli render laporan.docx hal1.png       # gambar halaman 1
```

[WordCraft](https://github.com/storytold/wordcraft) versi command-line, di-compile
ulang ke biner musl statis. Paket `fonts-office` ikut terpasang: Liberation
(pengganti Arial, Times New Roman, Courier New), Carlito (Calibri) dan
Caladea (Cambria) dengan ukuran huruf yang sama, jadi tata letak PDF cocok
dengan Word.

### AI lokal (llama.cpp)

`spk install llama-cpp` memasang [llama.cpp](https://github.com/ggml-org/llama.cpp)
(dibangun dari source) dan `senja-ai`. Semuanya berjalan di PC ini, tanpa akun
dan tanpa cloud. Model disimpan di `SENJA_DATA/ai`.

```
senja-ai models          # model pilihan (Apache-2.0) + kebutuhan RAM
senja-ai pull sedang     # unduh (ukuran + SHA-256 diperiksa, bisa dilanjutkan)
senja-ai chat            # ngobrol di terminal
senja-ai serve           # API OpenAI-compatible di http://127.0.0.1:8080/v1
senja-ai agent           # agen coding (opencode) memakai server lokal
```

| Model | Ukuran | RAM |
|-------|--------|-----|
| `mini` (Qwen3.5 0.8B) | 0,6 GB | 2 GB+ |
| `kecil` (Gemma 4 E2B) | 2,8 GB | 6 GB+ |
| `sedang` (Qwen3.5 4B, disarankan) | 3,0 GB | 8 GB+ |
| `coder` (Qwen3 Coder 30B-A3B) | 18 GB | 24 GB+ |

- Backend CPU dibuat untuk semua generasi x86-64 (SSE4.2 sampai AVX-512) dan
  dipilih otomatis saat berjalan. Belum ada akselerasi GPU.
- `senja-ai agent` mengunduh [opencode](https://github.com/anomalyco/opencode)
  2.4.5 (MIT) dari rilis resminya hanya setelah Anda setuju; checksum-nya
  dipatok. Untuk coding, model `coder` jauh lebih baik daripada model kecil.
- `llama-server` tidak menyertakan UI web (butuh build npm); pakai `chat`,
  `agent`, atau API-nya.

### VS Code (VSCodium)

Microsoft VS Code tidak boleh disebarkan ulang di ISO, jadi Senja memakai
[VSCodium](https://vscodium.com) (build VS Code sumber terbuka, MIT) dari
Flathub. `senja-install` menawarkannya; bila disetujui, VSCodium diunduh
(sekitar 4 GB ruang disk termasuk runtime Flatpak) saat Senja pertama kali
menyala dari disk. Bisa juga kapan saja:

```sh
senja-vscodium install   # atau "VSCodium (pasang)" di Aplikasi (F4)
senja-vscodium           # jalankan
senja-vscodium remove
```

Butuh partisi `SENJA_DATA` dan internet.

### Aplikasi grafis: Chromium, Chrome, dll. (Flatpak)

```sh
spk install flatpak xwayland                          # Flatpak 1.18 + Flathub, Xwayland 24.1
flatpak install flathub org.chromium.Chromium         # atau com.google.Chrome, dll.
```

Setelah terpasang, aplikasi muncul di **Aplikasi** (F4), di **Pencarian** (Alt+Spasi), dan di dock
saat berjalan. Dari terminal: `senja-app org.chromium.Chromium`, dan
`senja-app --list` untuk daftar aplikasi terpasang.

- Aplikasi Flatpak berjalan sebagai user biasa `senja` (uid 1000), bukan root,
  dengan sandbox bubblewrap/seccomp tetap aktif (Chrome menolak berjalan sebagai
  root tanpa mematikan sandbox). Desktop, `spk`, dan alat jaringan tetap root.
- Berkas aplikasi ada di `/home/senja` (Downloads, Documents, Pictures), yang
  muncul sebagai **Berkas Aplikasi** di aplikasi Berkas.
- Butuh partisi `SENJA_DATA`: runtime Flatpak berukuran 1–2 GB disimpan di
  sana (`/var/lib/flatpak`), bukan di RAM.
- `xwayland` dibutuhkan aplikasi yang hanya mendukung X11 (banyak aplikasi
  Electron, Java, Wine). Aplikasi Wayland seperti Chromium tidak memerlukannya.
- Saat pertama dibuka, Chrome meminta Anda menyetujui syarat layanan Google.

Membangun paket (cross-compile GCC 15 → musl, semua dari source upstream):

```sh
make toolchain             # sekali, cukup lama
make pkg P="git python"    # -> out/packages/ (INDEX ditandatangani .keys/spk.key)
make publish-packages
```

Kunci privat repo ada di `.keys/spk.key` (tidak ikut git). Simpan cadangannya:
tanpa kunci itu paket baru tidak bisa diterima ISO yang sudah beredar.

## Aplikasi asing (AppImage, .deb, .tar.*)

`senja-foreign` menjalankan software dari luar repo `spk` — `.AppImage`,
`.deb`, `.tar.xz`, `.tar.gz` — tanpa menyentuh repo bertanda tangan itu.
Butuh partisi `SENJA_DATA` terpasang; simpanannya di `/mnt/data/foreign`,
dan aplikasi terimpor muncul di **Aplikasi** (F4).

```sh
senja-foreign import <file> [--id ID] [--entry RELPATH] [--replace]
senja-foreign run <id> [argumen...]
senja-foreign list
senja-foreign remove <id>
senja-foreign export <id> <out.AppImage> [--bundle-glibc]  # AppImage portabel
#                                 (butuh squashfs-tools; --bundle-glibc menanam glibc-compat)
```

Mode ditentukan `senja-elfprobe` dari entry payload:

- `direct` — biner statis/musl, dijalankan langsung.
- `bundled` — loader glibc dibawa payload sendiri, dijalankan langsung.
- `namespace` — butuh glibc host: root menautkan library glibc 2.36
  Debian dari `glibc-compat` ke path standar (`/lib64`, multiarch) di
  rootfs tmpfs, lalu biner dijalankan lewat loader glibc normal.
  Butuh `spk install glibc-compat`; versi glibc yang dibutuhkan payload
  diverifikasi terhadap `glibc-compat` sebelum dijalankan.

Semua payload berjalan sebagai user `senja`, tidak pernah root.

Catatan keamanan:

- Aplikasi asing **tidak ditandatangani** dan hidup di luar repo spk —
  hanya impor berkas dari sumber yang Anda percaya.
- `.deb`: hanya `data.tar.*` yang diekstrak; skrip maintainer tidak
  pernah dijalankan. Bit setuid/setgid dicabut saat impor, dan AppImage
  dipasang read-only `nosuid,nodev`.
- Mount offset squashfs menunggu verifikasi QEMU: bila kernel menolak
  mount loop ber-offset, impor AppImage akan gagal di titik itu.

## Menyimpan data

Secara bawaan Senja berjalan dalam mode live. Beri label `SENJA_DATA` pada
sebuah partisi (ext2/3/4, FAT, atau exFAT) dan folder rumah `/root` akan
otomatis disimpan di sana setiap boot, begitu juga paket spk, aplikasi
Flatpak (`/var/lib/flatpak`), dan folder aplikasi `/home/senja`. Paket portable
Windows/Linux sudah membawa disk `senja-data.qcow2` untuk ini.

## Memperbarui sistem (tanpa install ulang)

Sistem Senja (kernel + initramfs) adalah satu berkas yang dimuat ke RAM, dan
semua yang berubah ada di `SENJA_DATA`. Jadi memperbarui berarti mengganti
berkas sistem itu saja; berkas, paket, dan aplikasi tetap ada.

```
senja-update            unduh versi terbaru (atau menu Senja > Perbarui Sistem)
senja-update check      periksa apakah ada versi baru
senja-update status     versi yang berjalan, yang disiapkan, dan riwayat
senja-update rollback   kembali ke versi sebelumnya
spk upgrade             perbarui paket spk
flatpak update          perbarui aplikasi Flatpak
```

Cara kerjanya:

- `senja-update` mengunduh kernel baru dan, bila perlu, paket driver
  ke `SENJA_DATA/system/`.
- Info versinya ditandatangani ed25519 dengan kunci yang sama dengan repo spk,
  dan setiap berkas diperiksa SHA-256-nya.
- Saat boot, sistem dari USB/ISO menyala, lalu langsung berpindah ke versi baru
  dengan kexec (tanpa bootloader). USB/ISO tidak pernah ditulis.
- Bila versi baru dua kali gagal menyala, Senja kembali ke sistem bawaan USB/ISO.

Tanpa `SENJA_DATA`, tulis ISO baru ke USB atau ganti berkas ISO di folder
Senja portable. Kexec tidak tersedia bila Secure Boot mengunci kernel.

Untuk pengelola proyek: `build/package.sh` membuat `out/release/update/`
(lewat `build/mkupdate.sh`), lalu `make publish-update` mengunggahnya.

## Batasan saat ini

- Render masih di CPU (tanpa akselerasi 3D), tapi tampil lewat KMS + vsync.
- Aplikasi Wayland memakai buffer memori (`wl_shm`); belum ada dmabuf.
  OpenGL ES tersedia lewat Mesa softpipe (render di CPU, cukup untuk
  WordCraft/GridCraft, tidak untuk game 3D); belum ada driver GPU Mesa. Chromium/Chrome tetap jalan
  (render di CPU). Xwayland juga tanpa akselerasi (tanpa GLX/glamor), jadi
  aplikasi X11 yang wajib OpenGL belum jalan. Clipboard X11 hanya teks.
- Belum ada xdg-desktop-portal: dialog buka/simpan berkas memakai dialog
  bawaan aplikasi, dan berbagi layar belum bisa.
- NVIDIA Turing ke atas (RTX) memakai framebuffer firmware (firmware GSP
  terlalu besar).
- Wi-Fi: Broadcom (brcmfmac/wl) dan kartu yang firmware-nya tidak ada di
  linux-firmware belum didukung. Gunakan kabel atau USB tethering.
- Suara: driver SOF belum ada. Di laptop Intel baru speaker/headphone
  biasanya tetap jalan lewat HDA, tapi mikrofon digital tidak; laptop yang
  codec-nya hanya lewat SoundWire belum bersuara. Bluetooth belum ada.
- Python bawaan ISO adalah MicroPython; CPython lengkap lewat `spk install python`.
- Browser grafis datang lewat Flatpak (lihat di atas) dan butuh `SENJA_DATA`.
  Tanpa itu, buka server dev (port 3000/5173/8080 diteruskan oleh paket
  portable) dari browser host.

## Lisensi

Kode Senja Desktop dan skrip build: MIT. Komponen upstream mengikuti
lisensinya masing-masing (Linux & BusyBox: GPLv2, musl: MIT, TinyCC: LGPL,
Lua: MIT, MicroPython: MIT, font: SIL OFL).
