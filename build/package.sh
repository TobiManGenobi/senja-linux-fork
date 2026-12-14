#!/bin/bash
# Membuat paket rilis: ISO, portable Windows, portable Linux, source.
set -euo pipefail
SRC=/src W=/work OUT=/src/out
. "$SRC/build/versions.sh"
V=$DISTRO_VERSION
R=$OUT/release; rm -rf "$R"; mkdir -p "$R"
FULL=$OUT/senja-$V-x86_64.iso          # + driver GPU & firmware (PC/laptop)
ISO=$OUT/senja-$V-x86_64-mini.iso      # tanpa paket driver: untuk VM & paket portable
cp "$FULL" "$R/senja-linux-$V-x86_64.iso"
cp "$ISO" "$R/senja-linux-$V-x86_64-mini.iso"
DEV=$OUT/senja-$V-x86_64-dev.iso          # + paket programmer bawaan (git, node, python, WordCraft, ...)
[ -f "$DEV" ] && cp "$DEV" "$R/senja-linux-$V-x86_64-dev.iso"

# ---------------- disk data persisten untuk paket portable (ext4 berlabel SENJA_DATA,
# qcow2 jarang: tumbuh sesuai isi, maksimum 16 GB). File, proyek & paket spk tersimpan di sini.
DATAIMG=$W/senja-data.qcow2
rm -f "$W/data.raw" "$DATAIMG"
truncate -s 16G "$W/data.raw"
mkfs.ext4 -q -L SENJA_DATA -m 0 -E root_owner=0:0 "$W/data.raw"
qemu-img convert -c -O qcow2 "$W/data.raw" "$DATAIMG"
rm -f "$W/data.raw"
echo "data disk: $(du -h "$DATAIMG" | cut -f1)"

# ---------------- Windows: QEMU portable + ISO + launcher
qexe=$W/dl/$(basename "$QEMU_WIN_URL")
[ -s "$qexe" ] || curl -fsSL -o "$qexe" "$QEMU_WIN_URL"
echo "$QEMU_WIN_SHA256  $qexe" | sha256sum -c --quiet - || { echo "checksum QEMU salah: $qexe" >&2; exit 1; }
q=$W/qemu-win; rm -rf "$q"; mkdir -p "$q"
7z x -y -o"$q" "$qexe" >/dev/null
P=$W/pkg-win/senja-linux-$V; rm -rf "$W/pkg-win"; mkdir -p "$P/qemu/share"
# binary + DLL yang benar-benar dibutuhkan (dicari rekursif)
need=(qemu-system-x86_64.exe qemu-system-x86_64w.exe)
declare -A seen
queue=("${need[@]}")
while [ ${#queue[@]} -gt 0 ]; do
    f=${queue[0]}; queue=("${queue[@]:1}")
    [ -n "${seen[$f]:-}" ] && continue; seen[$f]=1
    src=$(find "$q" -maxdepth 1 -iname "$f" | head -1)
    [ -n "$src" ] || continue
    cp "$src" "$P/qemu/"
    for d in $(x86_64-w64-mingw32-objdump -p "$src" | awk '/DLL Name:/ {print $3}'); do
        queue+=("$d")
    done
done
for b in bios-256k.bin vgabios-stdvga.bin kvmvapic.bin linuxboot_dma.bin multiboot_dma.bin; do
    cp "$q/share/$b" "$P/qemu/share/" 2>/dev/null || true
done
cp -r "$q/share/keymaps" "$P/qemu/share/" 2>/dev/null || true
[ -f "$q/COPYING" ] || { echo "COPYING QEMU tidak ada di installer" >&2; exit 1; }
cp "$q/COPYING" "$P/qemu/COPYING.txt"
cp "$ISO" "$P/senja-linux.iso"
cp "$DATAIMG" "$P/senja-data.qcow2"
cp "$SRC/package/windows/Start-Senja.bat" "$SRC/package/windows/README.txt" "$P/"
sed -i 's/$/\r/' "$P/Start-Senja.bat" "$P/README.txt"
(cd "$W/pkg-win" && rm -f "$R/senja-linux-$V-windows-x64.zip" && zip -qr9 "$R/senja-linux-$V-windows-x64.zip" "senja-linux-$V")
echo "windows: $(du -sh "$P" | cut -f1) uncompressed, $(ls "$P/qemu" | wc -l) files in qemu/"

# ---------------- Linux / macOS
L=$W/pkg-linux/senja-linux-$V; rm -rf "$W/pkg-linux"; mkdir -p "$L"
cp "$ISO" "$L/senja-linux.iso"
cp "$DATAIMG" "$L/senja-data.qcow2"
cp "$SRC/package/linux/start-senja.sh" "$SRC/package/linux/README.txt" "$L/"
tar -C "$W/pkg-linux" -czf "$R/senja-linux-$V-portable-linux.tar.gz" "senja-linux-$V"

# ---------------- pembaruan sistem (senja-update): kernel + paket driver + info versi bertanda tangan
bash "$SRC/build/mkupdate.sh" "$R/update"

# ---------------- source (kode Senja; kunci privat repo .keys/ TIDAK boleh ikut + tarball upstream yang dipakai)
tar -C "$SRC" --exclude='./out' --exclude='./desktop/build' --exclude='./website' --exclude='./.git' --exclude='./.keys' --exclude='./tools-rs/target' --exclude='./.gitignore' \
    --transform "s,^\.,senja-linux-$V-src," -czf "$R/senja-linux-$V-src.tar.gz" .
mkdir -p "$R/upstream"
for f in "$LINUX_URL" "$MUSL_URL" "$BUSYBOX_URL" "$SYSLINUX_URL" "$MAKE_URL" "$LUA_URL" "$MICROPY_URL" \
         "$LIBNL_URL" "$WPA_URL" "$IW_URL" "$WIFI_OPENSSL_URL" "$REGDB_URL" "$E2FS_URL" \
         "$BINUTILS_URL" "$GCC_URL" "$QEMU_WIN_URL" \
         "$LIBFFI_URL" "$WAYLAND_URL" "$WLPROTO_URL" "$XKBCOMMON_URL" "$XKBCONFIG_URL" \
         "$XCBPROTO_URL" "$XORGPROTO_URL" "$LIBXAU_URL" "$LIBXCB_URL" "$MESON_URL"; do
    cp "$W/dl/$(basename "$f")" "$R/upstream/"
done
cp "$W/dl/tcc-$TCC_COMMIT.tar.gz" "$R/upstream/"
cp "$W/dl/tweetnacl.c" "$W/dl/tweetnacl.h" "$R/upstream/"
cp "$W/dl/ui-font.ttf" "$W/dl/mono-font.ttf" "$W/dl/Inter-OFL.txt" "$W/dl/JetBrainsMono-OFL.txt" "$R/upstream/"
# ISO dev membawa paket dari ports/: source upstream tiap paket ikut (lisensi GPL dll.).
# Paket yang diambil dari repo belum tentu punya source di $W/dl: unduh + periksa sha256 resepnya.
# Resep biner resmi (nosrc=1, mis. nodejs) dilewati.
if [ -f "$DEV" ] && [ -f "$OUT/dev-pkgs.list" ]; then
    mkdir -p "$R/upstream/ports"
    while read -r n _; do
        ( set +eu
          url= srcfile= sha256= nosrc=
          . "$SRC/ports/$n/build" >/dev/null 2>&1
          [ "$n" = gcc-libs ] && { url=$GCC_URL sha256= srcfile=; }   # libstdc++/libgcc dari toolchain GCC
          [ -n "$url" ] && [ -z "$nosrc" ] || exit 0
          f=$W/dl/${srcfile:-$(basename "${url%%\?*}")}
          if [ ! -s "$f" ]; then
              curl -fsSL --retry 6 --retry-delay 3 --retry-all-errors -C - -o "$f.part" "$url" && mv "$f.part" "$f" ||
                  { echo "gagal mengunduh source $n: $url" >&2; exit 1; }
          fi
          [ -z "$sha256" ] || echo "$sha256  $f" | sha256sum -c --quiet - || { echo "checksum salah: $f" >&2; exit 1; }
          cp "$f" "$R/upstream/ports/" ) || exit 1
    done < "$OUT/dev-pkgs.list"
fi

# berkas font sekunder fonts-office (tabel EXTRA resepnya): salin yang ada di $W/dl
( set +eu
  GF= EXTRA=
  . "$SRC/ports/fonts-office/build" >/dev/null 2>&1
  mkdir -p "$R/upstream/ports"
  echo "$EXTRA" | while read -r p _; do
      [ -n "$p" ] || continue
      f=$W/dl/gf-${p//\//-}
      [ -f "$f" ] && cp "$f" "$R/upstream/ports/"
  done ) || exit 1

# crates Rust: vendor workspace tools-rs + port Rust yang sourcenya tersedia
mkdir -p "$R/upstream/crates"
CARGO=$W/hosttools/rust/bin/cargo
[ -x "$CARGO" ] || { echo "cargo tidak ada ($CARGO): vendor crates gagal" >&2; exit 1; }
export PATH="$W/hosttools/rust/bin:$PATH" CARGO_HOME=${CARGO_HOME:-$W/cargo}
"$CARGO" vendor --locked --manifest-path "$SRC/tools-rs/Cargo.toml" "$R/upstream/crates/tools-rs" >/dev/null \
    || { echo "cargo vendor tools-rs gagal" >&2; exit 1; }
for n in wordcraft gridcraft wordcraft-cli; do
    d=
    for c in "$W/src/$n" "$W/pkgbuild/$n/src"; do
        [ -f "$c/Cargo.toml" ] && d=$c && break
    done
    [ -n "$d" ] || continue
    "$CARGO" vendor --locked --manifest-path "$d/Cargo.toml" "$R/upstream/crates/$n" >/dev/null \
        || { echo "cargo vendor $n gagal" >&2; exit 1; }
done

(cd "$R" && sha256sum *.iso *.zip *.tar.gz > SHA256SUMS && cd upstream && find . -type f ! -name SHA256SUMS | sort | xargs sha256sum > SHA256SUMS)
[ -f "$SRC/.keys/spk.key" ] || { echo "ERROR: .keys/spk.key tidak ada - SHA256SUMS tidak ditandatangani" >&2; exit 1; }
openssl pkeyutl -sign -inkey "$SRC/.keys/spk.key" -rawin -in "$R/SHA256SUMS" -out "$R/SHA256SUMS.sig"
ls -la "$R" "$R/upstream"
