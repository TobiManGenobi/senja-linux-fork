#!/bin/sh
# Uji asap senja-foreign + senja-elfprobe tanpa mount kernel (butuh python3 + gcc/cargo).
#
# Mount di-shim: mount/umount/mountpoint palsu di $T/bin mengisi $STORE/mnt/<id>
# dari $T/payloads/<nama-appimage>/ sehingga alur import/run/boot/remove bisa
# diuji tanpa hak root. Mount loop sungguhan (kernel squashfs + offset) TIDAK
# diuji di sini — itu bagian verifikasi QEMU (Phase 0.1).
set -u

ROOT=$(cd "$(dirname "$0")/.." && pwd)
FOREIGN=$ROOT/rootfs/usr/bin/senja-foreign
T=$(mktemp -d /tmp/senja-foreign-smoke.XXXXXX) || exit 1
trap 'rm -rf "$T"' EXIT

PASS=0 FAIL=0 SKIP=0
ok()   { PASS=$((PASS+1)); echo "PASS: $*"; }
bad()  { FAIL=$((FAIL+1)); echo "FAIL: $*"; }
skip() { SKIP=$((SKIP+1)); echo "SKIP: $*"; }
expect_fail() { # expect_fail LABEL cmd...
    lbl=$1; shift
    if "$@" >"$T/out" 2>&1; then bad "$lbl (seharnya sukses)"; sed 's/^/    /' "$T/out"; else ok "$lbl"; fi
}
expect_ok() { # expect_ok LABEL cmd...
    lbl=$1; shift
    if "$@" >"$T/out" 2>&1; then ok "$lbl"; else bad "$lbl"; sed 's/^/    /' "$T/out"; fi
}

command -v python3 >/dev/null || { echo "python3 tidak ada"; exit 2; }

# --- bangun senja-elfprobe ---------------------------------------------------
if [ -n "${ELFPROBE:-}" ] && [ -x "${ELFPROBE:-}" ]; then
    EP=$ELFPROBE
else
    EG=$(command -v cargo || true)
    [ -n "$EG" ] || { echo "cargo tidak ada dan ELFPROBE tidak diberikan"; exit 2; }
    CARGO_TARGET_DIR="$T/target" cargo build -q --manifest-path "$ROOT/tools-rs/Cargo.toml" -p senja-elfprobe \
        >"$T/cargo.log" 2>&1 || { echo "cargo build senja-elfprobe gagal:"; cat "$T/cargo.log"; exit 2; }
    EP=$T/target/debug/senja-elfprobe
fi

STORE=$T/store; APPS=$T/apps; PAY=$T/payloads
mkdir -p "$T/bin" "$PAY"

# --- shim mount/umount/mountpoint -------------------------------------------
cat > "$T/bin/mount" <<'SH'
#!/bin/sh
[ "${SHIM_MOUNT_FAIL:-0}" = 1 ] && exit 1
for a in "$@"; do dst=$a; done
prev=
for a in "$@"; do src=$prev; prev=$a; done
[ -d "$dst" ] || exit 1
pd=$SHIM_PAYLOADS/${src##*/}
if [ ! -d "$pd" ]; then
    for d in "$SHIM_PAYLOADS"/*; do
        [ -f "$d/.payload-for" ] && [ "$(cat "$d/.payload-for")" = "${src##*/}" ] && { pd=$d; break; }
    done
fi
if [ -d "$pd" ]; then
    cp -a "$pd/." "$dst/" || exit 1
fi
: > "$dst/.shim-mounted"
SH
cat > "$T/bin/umount" <<'SH'
#!/bin/sh
for a in "$@"; do [ "$a" = "-l" ] || dst=$a; done
rm -f "$dst/.shim-mounted" 2>/dev/null
SH
cat > "$T/bin/mountpoint" <<'SH'
#!/bin/sh
for a in "$@"; do dst=$a; done
[ -f "$dst/.shim-mounted" ]
SH
chmod +x "$T/bin/mount" "$T/bin/umount" "$T/bin/mountpoint"
cp "$EP" "$T/bin/senja-elfprobe"
cp "$FOREIGN" "$T/bin/senja-foreign"; chmod +x "$T/bin/senja-foreign"
PATH=$T/bin:$PATH
export PATH SHIM_PAYLOADS=$PAY SENJA_FOREIGN_ROOT=$STORE SENJA_FOREIGN_APPS=$APPS

# --- fixtures ----------------------------------------------------------------
# ELF64 LE minimal: tanpa PT_INTERP (direct) atau dengan PT_INTERP (glibc).
python3 - "$T" <<'PY'
import os, struct, sys
t = sys.argv[1]
def elf(path, interp=None):
    e = bytearray(64)
    e[0:4] = b"\x7fELF"; e[4] = 2; e[5] = 1; e[6] = 1
    struct.pack_into("<HHIQQQIHHHHHH", e, 16, 2, 62, 1, 0, 64 if interp else 0, 0, 0, 64, 56,
                     1 if interp else 0, 0, 0, 0)
    out = bytearray(e)
    if interp:
        ib = interp.encode()
        ph = struct.pack("<IIQQQQQQ", 3, 4, 120, 0, 0, len(ib) + 1, 0, 1)
        out += ph + b"\0" * (120 - len(out))
        out += ib + b"\0"
    else:
        out = out[:64]
    open(path, "wb").write(out)
    os.chmod(path, 0o755)
def appimage(path, super_off):
    size = max(8192, super_off + 1024)
    b = bytearray(size)
    b[0:4] = b"\x7fELF"
    b[super_off:super_off+4] = b"hsqs"
    struct.pack_into("<I", b, super_off + 12, 131072)
    struct.pack_into("<H", b, super_off + 20, 1)
    struct.pack_into("<H", b, super_off + 22, 17)
    struct.pack_into("<H", b, super_off + 28, 4)
    struct.pack_into("<Q", b, super_off + 40, 256)
    open(path, "wb").write(b)

def payload_for(p, stored):
    open(os.path.join(p, ".payload-for"), "w").write(stored)

# payload 1: ELF statis (tanpa interp) -> direct; AppRun = skrip yang memanggil ELF
p = os.path.join(t, "payloads", "direct.AppImage")
os.makedirs(os.path.join(p, "usr/bin"), exist_ok=True)
payload_for(p, "directapp.appimage")
elf(os.path.join(p, "usr/bin/static-app"), None)
open(os.path.join(p, "AppRun"), "w").write('#!/bin/sh\nexec "$(dirname "$0")/usr/bin/static-app" "$@"\n')
os.chmod(os.path.join(p, "AppRun"), 0o755)

# payload 2: ELF glibc tanpa loader bundled -> namespace (ditolak)
p = os.path.join(t, "payloads", "glibc.AppImage")
os.makedirs(os.path.join(p, "usr/bin"), exist_ok=True)
payload_for(p, "glibcapp.appimage")
elf(os.path.join(p, "usr/bin/glibc-app"), "/lib64/ld-linux-x86-64.so.2")
open(os.path.join(p, "AppRun"), "w").write('#!/bin/sh\nexec ./usr/bin/glibc-app "$@"\n')
os.chmod(os.path.join(p, "AppRun"), 0o755)

# payload 3: loader glibc ikut dibundel + AppRun skrip nyata -> bundled (bisa run)
p = os.path.join(t, "payloads", "My Bundle.AppImage")
os.makedirs(os.path.join(p, "lib64"), exist_ok=True)
payload_for(p, "my-bundle.appimage")
elf(os.path.join(p, "lib64", "ld-linux-x86-64.so.2"), None)
open(os.path.join(p, "My Bundle.desktop"), "w").write(
    "[Desktop Entry]\nType=Application\nName=My Bundle\nExec=./AppRun %F\nIcon=mybundle\nTerminal=false\n")
open(os.path.join(p, "AppRun"), "w").write('#!/bin/sh\necho "ran:$1"\n')
os.chmod(os.path.join(p, "AppRun"), 0o755)

# payload 4: glibc dengan loader bundled + entry ELF -> bundled (probe ELF langsung)
p = os.path.join(t, "payloads", "bundled-elf.AppImage")
os.makedirs(os.path.join(p, "usr/bin"), exist_ok=True)
os.makedirs(os.path.join(p, "lib64"), exist_ok=True)
payload_for(p, "bundled-elf.appimage")
elf(os.path.join(p, "usr/bin/glibc-app"), "/lib64/ld-linux-x86-64.so.2")
elf(os.path.join(p, "lib64", "ld-linux-x86-64.so.2"), None)
open(os.path.join(p, "AppRun"), "w").write('#!/bin/sh\nexec ./usr/bin/glibc-app "$@"\n')
os.chmod(os.path.join(p, "AppRun"), 0o755)

# appimage: stub + superblock squashfs pada offset 8192
for n in ("direct.AppImage", "glibc.AppImage", "My Bundle.AppImage", "bundled-elf.AppImage"):
    appimage(os.path.join(t, n), 8192)
open(os.path.join(t, "not-an-appimage.bin"), "wb").write(b"hello world, no squashfs here\n")
PY

# --- 1. senja-elfprobe -------------------------------------------------------
out=$("$EP" offset "$T/direct.AppImage" 2>&1) && [ "$out" = "offset=8192" ] \
    && ok "offset: superblock di 8192" || bad "offset: hasil '$out'"
expect_fail "offset: berkas tanpa squashfs ditolak" "$EP" offset "$T/not-an-appimage.bin"

out=$(cat "$PAY/direct.AppImage/AppRun")
pr=$("$EP" probe "$PAY/direct.AppImage" AppRun 2>&1) && echo "$pr" | grep -qx 'mode=direct' \
    && ok "probe: ELF statis via AppRun -> direct" || bad "probe: direct ($pr)"
pr=$("$EP" probe "$PAY/glibc.AppImage" AppRun 2>&1) && echo "$pr" | grep -qx 'mode=namespace' \
    && ok "probe: glibc tanpa loader -> namespace" || bad "probe: namespace ($pr)"
pr=$("$EP" probe "$PAY/bundled-elf.AppImage" AppRun 2>&1) && echo "$pr" | grep -qx 'mode=bundled' \
    && ok "probe: glibc dengan loader -> bundled" || bad "probe: bundled ($pr)"
pr=$("$EP" probe "$PAY/My Bundle.AppImage" AppRun 2>&1) && echo "$pr" | grep -qx 'mode=bundled' \
    && ok "probe: skrip + loader bundled -> bundled" || bad "probe: skrip bundled ($pr)"
expect_fail "probe: entry ../ ditolak" "$EP" probe "$PAY/direct.AppImage" ../AppRun

# --- 2. list kosong / guard SENJA_DATA --------------------------------------
: > "$T/out"; ln=$(senja-foreign list | wc -l)
[ "$ln" = 0 ] && ok "list kosong" || bad "list kosong: $ln baris"
if mountpoint -q /mnt/data 2>/dev/null; then
    skip "guard SENJA_DATA (/mnt/data terpasang di mesin ini)"
else
    expect_fail "tanpa SENJA_DATA menolak" env -u SENJA_FOREIGN_ROOT "$FOREIGN" import "$T/direct.AppImage"
fi

# --- 3. import menolak yang buruk -------------------------------------------
expect_fail "import: non-AppImage ditolak" "$FOREIGN" import "$T/not-an-appimage.bin"
[ ! -e "$STORE/not-an-appimage.bin.appimage" ] && [ ! -d "$STORE/db/not-an-appimage.bin" ] \
    && ok "import: tidak ada sisa setelah non-AppImage" || bad "import: ada sisa setelah non-AppImage"
expect_fail "import: id ../evil ditolak" "$FOREIGN" import "$T/direct.AppImage" --id ../evil
expect_fail "import: id huruf besar ditolak" "$FOREIGN" import "$T/direct.AppImage" --id Evil
expect_fail "import: entry ../x ditolak" "$FOREIGN" import "$T/direct.AppImage" --entry ../AppRun
expect_fail "import: glibc (namespace) ditolak" "$FOREIGN" import "$T/glibc.AppImage" --id glibcapp
[ ! -e "$STORE/glibcapp.appimage" ] && [ ! -d "$STORE/db/glibcapp" ] && [ ! -e "$STORE/mnt/glibcapp" ] \
    && [ ! -e "$APPS/senja-foreign-glibcapp.desktop" ] \
    && ok "import: glibc bersih tanpa sisa" || bad "import: sisa setelah glibc ditolak"
expect_fail "import: mount gagal dibersihkan" env SHIM_MOUNT_FAIL=1 "$FOREIGN" import "$T/direct.AppImage" --id failmount
[ ! -e "$STORE/failmount.appimage" ] && [ ! -d "$STORE/db/failmount" ] \
    && ok "import: mount gagal tanpa sisa" || bad "import: sisa setelah mount gagal"

# --- 4. import + run + boot + replace + remove ------------------------------
expect_ok "import: bundled 'My Bundle.AppImage'" "$FOREIGN" import "$T/My Bundle.AppImage"
ID=my-bundle
[ -f "$STORE/$ID.appimage" ] && [ -d "$STORE/db/$ID" ] && [ -d "$STORE/mnt/$ID" ] \
    && ok "import: store lengkap" || bad "import: store tidak lengkap"
m=$(cat "$STORE/db/$ID/manifest")
for k in "id=$ID" "offset=8192" "mode=bundled" "entry=AppRun"; do
    echo "$m" | grep -qx "$k" || bad "manifest tidak memuat $k"
done
ok "manifest berisi field yang diharapkan"
grep -qx 'Exec=senja-foreign run my-bundle' "$STORE/db/$ID/desktop" \
    && grep -qx 'Icon=.*/mnt/my-bundle/mybundle.png' "$STORE/db/$ID/desktop" 2>/dev/null \
    || { grep -qx 'Exec=senja-foreign run my-bundle' "$STORE/db/$ID/desktop" \
         && ok "desktop: Exec ditulis ulang" || bad "desktop: Exec tidak ditulis ulang"; }
[ -f "$APPS/senja-foreign-$ID.desktop" ] && ok "menu entry dibuat" || bad "menu entry tidak ada"
senja-foreign list | grep -q "^$ID bundled " && ok "list memuat id" || bad "list tidak memuat id"

out=$(senja-foreign run "$ID" halo 2>&1); [ "$out" = "ran:halo" ] \
    && ok "run: menjalankan AppRun dengan argumen" || bad "run: '$out'"

expect_fail "import: duplikat tanpa --replace ditolak" "$FOREIGN" import "$T/My Bundle.AppImage"
expect_ok "import: --replace" "$FOREIGN" import "$T/My Bundle.AppImage" --replace
rm -f "$APPS/senja-foreign-$ID.desktop"
senja-foreign boot >"$T/out" 2>&1 && [ -f "$APPS/senja-foreign-$ID.desktop" ] \
    && ok "boot: menu dipulihkan" || { bad "boot: menu tidak dipulihkan"; cat "$T/out"; }
rm -rf "$STORE/mnt/$ID"
senja-foreign boot >"$T/out" 2>&1 && mountpoint -q "$STORE/mnt/$ID" \
    && ok "boot: mount dipasang kembali" || { bad "boot: tidak mount ulang"; cat "$T/out"; }

expect_ok "remove" "$FOREIGN" remove "$ID"
[ ! -e "$STORE/$ID.appimage" ] && [ ! -d "$STORE/db/$ID" ] && [ ! -d "$STORE/mnt/$ID" ] \
    && [ ! -e "$APPS/senja-foreign-$ID.desktop" ] \
    && ok "remove: bersih" || bad "remove: ada sisa"
expect_fail "remove: id tak terpasang ditolak" "$FOREIGN" remove "$ID"

# import langsung (mode direct) tetap diterima
expect_ok "import: direct" "$FOREIGN" import "$T/direct.AppImage" --id directapp
senja-foreign list | grep -q '^directapp direct direct.AppImage$' && ok "list: directapp direct" || bad "list: directapp"

# --- 5. Phase 2: verneed, compat glibc, namespace mode, deb/tar --------------
# binari glibc asli dari host: interp ld-linux, kebutuhan GLIBC_x.y nyata.
have_gcc=0; have_ar=0; have_bwrap=1 # mode namespace kini via loader compat, bwrap tak lagi wajib
command -v gcc >/dev/null && have_gcc=1
command -v ar >/dev/null && have_ar=1
command -v bwrap >/dev/null && have_bwrap=1
COMPAT=
if [ -f /tmp/stage/pkg/usr/foreign/glibc/VERSION ]; then
    COMPAT=$T/glibc
    cp -a /tmp/stage/pkg/usr/foreign/glibc "$COMPAT"
fi

if [ "$have_gcc" = 1 ]; then
    printf '#include <stdio.h>\nint main(void){puts("hello-glibc");return 0;}\n' > "$T/hello.c"
    gcc -o "$T/hello" "$T/hello.c" 2>/dev/null && have_gcc=1 || have_gcc=0
fi

# verneed CLI pada binari asli
if [ "$have_gcc" = 1 ]; then
    vn=$("$EP" verneed "$T/hello" 2>&1)
    echo "$vn" | grep -q '^maxglibc=2\.' && ok "verneed: hello host -> $vn" || bad "verneed: hello host ($vn)"
else
    skip "verneed binari asli (gcc tidak ada)"
fi

if [ "$have_gcc" = 1 ] && [ -n "$COMPAT" ]; then
    # payload tar.gz berisi binari glibc (mode namespace via tar langsung)
    python3 - "$T" <<'PY'
import io, os, sys, tarfile
t = sys.argv[1]
os.makedirs(os.path.join(t, "nsstage", "usr", "bin"), exist_ok=True)
os.makedirs(os.path.join(t, "nsstage", "usr", "share", "applications"), exist_ok=True)
import shutil
shutil.copy(os.path.join(t, "hello"), os.path.join(t, "nsstage", "usr", "bin", "hello"))
open(os.path.join(t, "nsstage", "usr", "share", "applications", "hello.desktop"), "w").write(
    "[Desktop Entry]\nType=Application\nName=HelloAsing\nExec=hello %U\nIcon=hello\n")
with tarfile.open(os.path.join(t, "hello-asing.tar.gz"), "w:gz") as tf:
    tf.add(os.path.join(t, "nsstage"), arcname=".")
# .deb minimal: ar(debian-binary, control.tar.gz, data.tar.xz)
def ar_member(name, data):
    hdr = f"{name:<16}{0:<12}{0:<6}{0:<6}{0o100644:<8o}{len(data):<10}`\n".encode()
    pad = b"\n" if len(data) % 2 else b""
    return hdr + data + pad
ar = bytearray(b"!<arch>\n")
ar += ar_member("debian-binary", b"2.0\n")
ctrl = io.BytesIO()
with tarfile.open(fileobj=ctrl, mode="w:gz") as tf:
    ti = tarfile.TarInfo("control")
    body = b"Package: helloasing\nVersion: 1.0\nArchitecture: amd64\nMaintainer: uji\n"
    ti.size = len(body)
    tf.addfile(ti, io.BytesIO(body))
ar += ar_member("control.tar.gz", ctrl.getvalue())
data = io.BytesIO()
with tarfile.open(fileobj=data, mode="w:xz") as tf:
    tf.add(os.path.join(t, "nsstage"), arcname=".")
ar += ar_member("data.tar.xz", data.getvalue())
open(os.path.join(t, "hello-asing.deb"), "wb").write(ar)
PY
    # tanpa compat: namespace ditolak
    expect_fail "namespace: tanpa compat ditolak" "$FOREIGN" import "$T/hello-asing.tar.gz" --id nsapp
    # dengan compat: tar diimpor sebagai dir payload mode namespace
    expect_ok "namespace: tar+compat diimpor" env SENJA_GLIBC_COMPAT="$COMPAT" "$FOREIGN" import "$T/hello-asing.tar.gz" --id nsapp
    grep -qx 'kind=dir' "$STORE/db/nsapp/manifest" && grep -qx 'mode=namespace' "$STORE/db/nsapp/manifest" \
        && ok "namespace: manifest kind/mode" || bad "namespace: manifest salah"
    senja-foreign list | grep -q '^nsapp namespace ' && ok "namespace: list" || bad "namespace: list"
    if [ "$have_bwrap" = 1 ]; then
        out=$(SENJA_GLIBC_COMPAT="$COMPAT" senja-foreign run nsapp 2>&1)
        [ "$out" = "hello-glibc" ] && ok "namespace: loader compat menjalankan binari glibc" || bad "namespace run: '$out'"
    else
        skip "namespace run (bwrap tidak ada)"
    fi
    # .deb: payload yang sama lewat jalur ar+data.tar (maintainer script dibuang)
    if [ "$have_ar" = 1 ]; then
        expect_ok "deb: diimpor sebagai dir payload" env SENJA_GLIBC_COMPAT="$COMPAT" "$FOREIGN" import "$T/hello-asing.deb" --id debapp
        grep -qx 'kind=dir' "$STORE/db/debapp/manifest" && ok "deb: manifest kind=dir" || bad "deb: manifest salah"
        if [ "$have_bwrap" = 1 ]; then
            out=$(SENJA_GLIBC_COMPAT="$COMPAT" senja-foreign run debapp 2>&1)
            [ "$out" = "hello-glibc" ] && ok "deb: loader compat menjalankan payload deb" || bad "deb run: '$out'"
        fi
        expect_ok "deb: remove" env SENJA_GLIBC_COMPAT="$COMPAT" "$FOREIGN" remove debapp
        [ ! -d "$STORE/payload/debapp" ] && ok "deb: payload terhapus" || bad "deb: payload tersisa"
    else
        skip "deb (ar tidak ada)"
    fi
    expect_ok "namespace: remove" env SENJA_GLIBC_COMPAT="$COMPAT" "$FOREIGN" remove nsapp
else
    skip "namespace/deb (gcc atau compat tree tidak ada)"
fi

# --- 6. Phase 3: export, fallback unsquashfs, %-code --------------------------
# Shim mksquashfs: tulis superblock palsu yang valid + simpan salin sumbernya
# untuk diperiksa isinya. Shim unsquashfs: salin payload menurut .payload-for.
cat > "$T/bin/mksquashfs" <<'SH'
#!/bin/sh
rm -rf "$SHIM_PAYLOADS/last-mksquashfs-src" 2>/dev/null
cp -a "$1" "$SHIM_PAYLOADS/last-mksquashfs-src" 2>/dev/null
python3 -c "
import struct,sys
b=bytearray(8192)
b[4096:4100]=b'hsqs'
struct.pack_into('<I',b,4096+12,131072)
struct.pack_into('<H',b,4096+20,1)
struct.pack_into('<H',b,4096+22,17)
struct.pack_into('<H',b,4096+28,4)
struct.pack_into('<Q',b,4096+40,256)
open(sys.argv[1],'wb').write(b)" "$2"
SH
cat > "$T/bin/unsquashfs" <<'SH'
#!/bin/sh
dest= src=
while [ $# -gt 0 ]; do
    case "$1" in
        -dest) shift; dest=$1 ;;
        -offset) shift ;;
        -*) ;;
        *) src=$1 ;;
    esac
    shift
done
pd=$SHIM_PAYLOADS/${src##*/}
if [ ! -d "$pd" ]; then
    for d in "$SHIM_PAYLOADS"/*; do
        [ -f "$d/.payload-for" ] && [ "$(cat "$d/.payload-for")" = "${src##*/}" ] && { pd=$d; break; }
    done
fi
mkdir -p "$dest" && cp -a "$pd/." "$dest/"
SH
chmod +x "$T/bin/mksquashfs" "$T/bin/unsquashfs"
# stub runtime 4096 byte (elfprobe harus menemukan hsqs tepat di offsetnya)
python3 -c "
import sys
open(sys.argv[1],'wb').write(b'RUNTIMEELF'+bytes(4096-10))" "$T/appimage-runtime"
export SENJA_APPIMAGE_RUNTIME=$T/appimage-runtime

# %-kode: %i/%c dibuang sebelum AppRun melihat $1 (my-bundle masih terpasang? tidak:
# sudah di-remove di bagian 4 — impor ulang sebentar untuk uji ini + export cepat)
expect_ok "p3: impor ulang my-bundle" "$FOREIGN" import "$T/My Bundle.AppImage"
out=$(senja-foreign run my-bundle %i %c arg1 2>&1)
[ "$out" = "ran:arg1" ] && ok "run: %-kode %i/%c dibuang" || bad "run %-kode: '$out'"
cmp -s "$STORE/my-bundle.appimage" "$T/exported-fast.AppImage" 2>/dev/null
expect_ok "export: appimage kind (salin cepat)" "$FOREIGN" export my-bundle "$T/exported-fast.AppImage"
cmp -s "$STORE/my-bundle.appimage" "$T/exported-fast.AppImage" \
    && ok "export: berkas identik dengan aslinya" || bad "export cepat: isi beda"

# export dir payload (nsapp dari tar, mode namespace) -> AppImage portabel
if [ "$have_gcc" = 1 ] && [ -n "$COMPAT" ]; then
    expect_ok "p3: impor nsapp untuk export" env SENJA_GLIBC_COMPAT="$COMPAT" "$FOREIGN" import "$T/hello-asing.tar.gz" --id nsappx
    expect_ok "export: dir payload" env SENJA_GLIBC_COMPAT="$COMPAT" "$FOREIGN" export nsappx "$T/hello-asing-export.AppImage"
    off=$(senja-elfprobe offset "$T/hello-asing-export.AppImage" 2>&1)
    # shim mksquashfs menaruh superblock di +4096 berkasnya sendiri -> 4096+4096;
    # mksquashfs sungguhan menaruhnya di awal berkas (offset=ukuran stub)
    [ "$off" = "offset=8192" ] && ok "export: offset squashfs setelah stub" || bad "export: offset '$off'"
    [ -f "$PAY/last-mksquashfs-src/AppRun" ] && ok "export: AppRun digenerate untuk entry ELF" || bad "export: AppRun tidak ada"
    # --bundle-glibc: loader ikut tertanam + AppRun memanggilnya eksplisit
    expect_ok "export: --bundle-glibc" env SENJA_GLIBC_COMPAT="$COMPAT" "$FOREIGN" export nsappx "$T/hello-bg.AppImage" --bundle-glibc
    grep -q 'foreign-glibc/lib64/ld-linux' "$PAY/last-mksquashfs-src/AppRun" \
        && [ -f "$PAY/last-mksquashfs-src/lib/foreign-glibc/lib64/ld-linux-x86-64.so.2" ] \
        && ok "export: glibc tertanam + AppRun eksplisit" || bad "export --bundle-glibc: isi salah"
    # round-trip: impor berkas hasil export (payload oleh shim mount)
    python3 - "$T" "$PAY" <<'PY'
import os, shutil, sys
t, pay = sys.argv[1], sys.argv[2]
p = os.path.join(pay, "exported")
os.makedirs(os.path.join(p, "usr", "bin"), exist_ok=True)
open(os.path.join(p, ".payload-for"), "w").write("roundtrip.appimage")
shutil.copy(os.path.join(t, "hello"), os.path.join(p, "usr", "bin", "hello"))
# AppRun = salinan ELF hello itu sendiri: di host uji /bin/sh adalah glibc dinamis
# 2.41 (gagal di namespace compat 2.36); BusyBox statis Senja tidak kena masalah ini
shutil.copy(os.path.join(t, "hello"), os.path.join(p, "AppRun"))
os.chmod(os.path.join(p, "AppRun"), 0o755)
# payload yang sama untuk uji fallback unsquashfs (nama simpan fallbackapp)
src = os.path.join(pay, "My Bundle.AppImage")
dst = os.path.join(pay, "fallback")
if os.path.isdir(src) and not os.path.exists(dst):
    shutil.copytree(src, dst)
    open(os.path.join(dst, ".payload-for"), "w").write("fallbackapp.appimage")
PY
    expect_ok "export: re-impor hasil export" env SENJA_GLIBC_COMPAT="$COMPAT" "$FOREIGN" import "$T/hello-asing-export.AppImage" --id roundtrip
    if [ "$have_bwrap" = 1 ]; then
        out=$(SENJA_GLIBC_COMPAT="$COMPAT" senja-foreign run roundtrip 2>&1)
        [ "$out" = "hello-glibc" ] && ok "export: round-trip jalan via loader compat" || bad "round-trip run: '$out'"
    fi
    expect_ok "export: remove roundtrip" env SENJA_GLIBC_COMPAT="$COMPAT" "$FOREIGN" remove roundtrip
    expect_ok "export: remove nsappx" env SENJA_GLIBC_COMPAT="$COMPAT" "$FOREIGN" remove nsappx
else
    skip "export dir payload (gcc/compat tidak ada)"
fi

# fallback unsquashfs: mount sengaja gagal -> ekstraksi, kind=dir
expect_ok "fallback: mount gagal lalu unsquashfs" env SHIM_MOUNT_FAIL=1 "$FOREIGN" import "$T/My Bundle.AppImage" --id fallbackapp
grep -qx 'kind=dir' "$STORE/db/fallbackapp/manifest" 2>/dev/null \
    && ok "fallback: manifest kind=dir" || bad "fallback: manifest bukan dir"
[ ! -e "$STORE/fallbackapp.appimage" ] && ok "fallback: berkas appimage tidak disimpan" || bad "fallback: appimage tersimpan"
out=$(senja-foreign run fallbackapp zz 2>&1)
[ "$out" = "ran:zz" ] && ok "fallback: run dari payload hasil ekstrak" || bad "fallback run: '$out'"
expect_ok "fallback: remove" "$FOREIGN" remove fallbackapp
expect_ok "p3: remove my-bundle" "$FOREIGN" remove my-bundle

echo "ringkasan: $PASS lulus, $FAIL gagal, $SKIP dilewati"
[ "$FAIL" = 0 ]
