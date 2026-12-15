#!/bin/bash
# Senja Linux - membangun paket spk dari resep di ports/ (di dalam container build).
#
#   ports.sh toolchain            cross-compiler GCC + binutils -> x86_64-linux-musl
#   ports.sh keygen               buat kunci tanda tangan repo (sekali saja)
#   ports.sh build NAMA...        bangun paket (dependensi build ikut dibangun)
#   ports.sh all                  bangun semua resep
#   ports.sh index                tulis ulang INDEX + INDEX.sig repo
#
# Hasil: $W/repo/x86_64/*.spk + INDEX + INDEX.sig  (diunggah ke /packages/)
set -euo pipefail

SRC=${SRC:-/src}
W=${WORK:-/work}
JOBS=${JOBS:-$(nproc)}
. "$SRC/build/versions.sh"

DL=$W/dl
TARGET=x86_64-linux-musl
TC=$W/tc                         # toolchain (berjalan di host build)
TCSYS=$TC/sysroot                # sysroot target: musl + header + paket yang sudah dibangun
REPO=$W/repo/x86_64
KEYDIR=$SRC/.keys                # kunci privat: di disk pemilik proyek, tidak ikut rilis
PORTS=$SRC/ports
HOSTTOOLS=$W/hosttools           # tool yang perlu versi sama di host (mis. python)

mkdir -p "$DL" "$W/src" "$W/.stamps" "$REPO" "$W/pkgbuild"

log()  { printf '\n\033[1;35m==> %s\033[0m\n' "$*"; }
have() { [ -f "$W/.stamps/$1" ]; }
mark() { touch "$W/.stamps/$1"; }

fetch() { # fetch URL [nama-file]
    local url=$1 f=$DL/${2:-$(basename "${1%%\?*}")}
    if [ ! -s "$f" ]; then
        curl -fsSL --retry 6 --retry-delay 3 --retry-all-errors -C - -o "$f.part" "$url" >&2
        mv "$f.part" "$f"
    fi
    echo "$f"
}

unpack() { # unpack ARCHIVE DIR
    rm -rf "$2"; mkdir -p "$2"
    tar -xf "$1" -C "$2" --strip-components=1
}

# --------------------------------------------------------------------------
stage_toolchain() {
    have toolchain-$GCC_VER && return
    have musl || { echo "jalankan dulu: build.sh musl" >&2; exit 1; }
    log "Toolchain: binutils $BINUTILS_VER + GCC $GCC_VER -> $TARGET"
    rm -rf "$TC"; mkdir -p "$TCSYS"
    cp -a "$W/sysroot/." "$TCSYS/"
    # symlink loader musl menunjuk path absolut di build host: buat relatif
    ln -sfn ../usr/lib/libc.so "$TCSYS/lib/ld-musl-x86_64.so.1"

    local b=$W/src/binutils g=$W/src/gcc
    unpack "$(fetch_sum "$BINUTILS_URL" "$BINUTILS_SHA256")" "$b"
    mkdir -p "$b/build"
    (cd "$b/build" && ../configure --target=$TARGET --prefix="$TC" --with-sysroot="$TCSYS" \
        --disable-nls --disable-werror --disable-multilib --disable-gprofng --enable-deterministic-archives >/dev/null \
     && make -j"$JOBS" >/dev/null && make install >/dev/null)

    unpack "$(fetch_sum "$GCC_URL" "$GCC_SHA256")" "$g"
    mkdir -p "$g/build"
    (cd "$g/build" && ../configure --target=$TARGET --prefix="$TC" --with-sysroot="$TCSYS" \
        --enable-languages=c,c++ --disable-multilib --disable-nls --disable-werror \
        --disable-libsanitizer --disable-libssp --disable-libquadmath --disable-libitm \
        --disable-libvtv --disable-gnu-indirect-function --disable-libmudflap \
        --enable-shared --enable-threads=posix --enable-tls --enable-initfini-array \
        --enable-__cxa_atexit --enable-libstdcxx-time=rt --enable-default-pie \
        --enable-default-ssp --with-system-zlib >/dev/null \
     && make -j"$JOBS" >/dev/null && make install-strip >/dev/null)

    # uji cepat: C dan C++ dinamis dengan musl
    printf '#include <stdio.h>\nint main(){puts("ok");}\n' > "$W/t.c"
    printf '#include <iostream>\nint main(){std::cout<<"ok\\n";}\n' > "$W/t.cc"
    "$TC/bin/$TARGET-gcc" "$W/t.c" -o "$W/t-c"
    "$TC/bin/$TARGET-g++" "$W/t.cc" -o "$W/t-cc"
    file "$W/t-c" "$W/t-cc"
    rm -f "$W"/t.c "$W"/t.cc "$W"/t-c "$W"/t-cc
    rm -rf "$b" "$g"
    mark toolchain-$GCC_VER
}

# --------------------------------------------------------------------------
stage_keygen() {
    mkdir -p "$KEYDIR"; chmod 700 "$KEYDIR"
    if [ -f "$KEYDIR/spk.key" ]; then echo "kunci sudah ada: $KEYDIR/spk.key"; else
        openssl genpkey -algorithm ed25519 -out "$KEYDIR/spk.key"
        chmod 600 "$KEYDIR/spk.key"
    fi
    openssl pkey -in "$KEYDIR/spk.key" -pubout -outform DER | tail -c 32 | xxd -p -c 64 > "$SRC/rootfs/etc/spk/senja.pub"
    echo "kunci publik: $(cat "$SRC/rootfs/etc/spk/senja.pub")"
}

# --------------------------------------------------------------------------
# Resep: ports/NAMA/build (bash). Variabel: name version release desc license
# url sha256 [srcfile] deps (runtime) makedeps (build saja, dari ports lain).
# Fungsi build() dijalankan di $S (source), memasang ke $PKG.
# Opsional: hostbuild() (tool host yang dibutuhkan saat cross-compile).

recipe_var() { # recipe_var NAMA VAR
    ( unset name version release desc url sha256 deps makedeps
      . "$PORTS/$1/build"; eval "echo \"\${$2:-}\"" )
}

declare -A BUILT
build_one() {
    local n=$1 d
    [ -n "${BUILT[$n]:-}" ] && return
    BUILT[$n]=1
    [ -f "$PORTS/$n/build" ] || { echo "resep tidak ada: $n" >&2; exit 1; }
    for d in $(recipe_var "$n" makedeps) $(recipe_var "$n" deps); do build_one "$d"; done

    (   set -euo pipefail
        name= version= release=1 desc= license= url= sha256= srcfile= deps= makedeps= nostrip= nosysroot= hostbuild_standalone=
        . "$PORTS/$n/build"
        local spk="$REPO/$name-$version-$release.spk"
        local stamp="$W/.stamps/port-$name-$version-$release"
        local mark="$TCSYS/.spk/$name-$version-$release"
        if [ -f "$spk" ] && [ -f "$stamp" ] && [ ! "$PORTS/$n/build" -nt "$stamp" ]; then
            # paket dari repo (mis. volume kerja baru): header + library tetap harus ada di sysroot
            if [ -z "$nosysroot" ] && [ ! -f "$mark" ]; then
                local x; x=$(mktemp -d)
                unsquashfs -q -n -d "$x/p" "$spk" >/dev/null && rm -rf "$x/p/.spk" && cp -a "$x/p/." "$TCSYS/"
                rm -rf "$x"; mkdir -p "$TCSYS/.spk"; touch "$mark"
                echo "  $name $version-$release: sudah ada (dipasang ke sysroot)"
            else
                echo "  $name $version-$release: sudah ada"
            fi
            # tool host dari resep ini (mis. wayland-scanner) tetap dibutuhkan paket lain;
            # hanya resep yang mengunduh source host-nya sendiri (hostbuild_standalone=1)
            [ -n "$hostbuild_standalone" ] && { S=$W/src PKG= FILES=$PORTS/$n; hostbuild; }
            exit 0
        fi
        log "Paket $name $version-$release"
        local B=$W/pkgbuild/$name
        rm -rf "$B"; mkdir -p "$B/src" "$B/pkg"
        S=$B/src PKG=$B/pkg FILES=$PORTS/$n
        if [ -n "$url" ]; then
            local f; f=$(fetch "$url" "${srcfile:-}")
            if [ -n "$sha256" ]; then
                echo "$sha256  $f" | sha256sum -c --quiet - || { echo "checksum salah: $f" >&2; exit 1; }
            else
                echo "  (sha256 belum diisi) $(sha256sum "$f" | cut -d' ' -f1)"
            fi
            case "$f" in *.tar.*|*.tgz) unpack "$f" "$S" ;; *) cp "$f" "$S/" ;; esac
        fi
        export PATH="$TC/bin:$HOSTTOOLS/bin:$PATH"
        export CC=$TARGET-gcc CXX=$TARGET-g++ AR=$TARGET-ar RANLIB=$TARGET-ranlib \
               STRIP=$TARGET-strip LD=$TARGET-ld NM=$TARGET-nm OBJDUMP=$TARGET-objdump \
               READELF=$TARGET-readelf
        export CFLAGS="-O2 -pipe" CXXFLAGS="-O2 -pipe" LDFLAGS="-Wl,--as-needed"
        export PKG_CONFIG_SYSROOT_DIR=$TCSYS PKG_CONFIG_LIBDIR=$TCSYS/usr/lib/pkgconfig:$TCSYS/usr/share/pkgconfig
        export PKG_CONFIG_PATH=
        # komponen GnuPG mencari libgpg-error lewat gpgrt-config (versi sysroot, bukan host)
        export GPGRT_CONFIG="$TCSYS/usr/bin/gpgrt-config --libdir=$TCSYS/usr/lib"
        HOSTCONF="--build=x86_64-pc-linux-gnu --host=$TARGET --prefix=/usr --sysconfdir=/etc --localstatedir=/var --mandir=/usr/share/man --disable-nls"
        SYSROOT=$TCSYS
        cd "$S"
        if declare -F hostbuild >/dev/null; then hostbuild; cd "$S"; fi
        build

        # rapikan isi paket
        cd "$PKG"
        # selamatkan LICENSE*/COPYING* sebelum doc dibuang (basename yang sudah ada dilewati)
        local licd=$PKG/usr/share/licenses/$name
        { find "$PKG/usr/share/doc" "$PKG/usr/share" -maxdepth 4 \
            \( -iname 'LICENSE*' -o -iname 'COPYING*' \) -type f 2>/dev/null
          find "$PKG" -maxdepth 2 \( -iname 'LICENSE*' -o -iname 'COPYING*' \) -type f 2>/dev/null
        } | sort -u | while IFS= read -r lf; do
            [ -f "$licd/$(basename "$lf")" ] || { mkdir -p "$licd"; cp "$lf" "$licd/"; }
        done || true
        rm -rf usr/share/info usr/share/doc usr/share/gtk-doc usr/share/locale
        find . -name '*.la' -delete
        if [ -z "$nostrip" ]; then
            find . -type f 2>/dev/null | while read -r x; do
                case "$(file -b "$x")" in
                    ELF*executable*|ELF*shared\ object*) $TARGET-strip --strip-unneeded "$x" 2>/dev/null || true ;;
                    current\ ar\ archive*) $TARGET-strip --strip-debug "$x" 2>/dev/null || true ;;
                esac
            done || true
        fi
        # header + library ikut ke sysroot agar paket berikutnya bisa memakainya
        [ -n "$nosysroot" ] || { cp -a "$PKG/." "$TCSYS/"; mkdir -p "$TCSYS/.spk"; touch "$mark"; }

        local isz; isz=$(du -sb "$PKG" | cut -f1)
        mkdir -p "$PKG/.spk"
        cat > "$PKG/.spk/info" <<EOF
name=$name
version=$version-$release
desc=$desc
license=$license
deps=$deps
size=$isz
EOF
        (cd "$PKG" && find . ! -path './.spk*' ! -type d | sed 's,^\.,,' | sort > .spk/files)
        rm -f "$REPO/$name"-[0-9]*.spk
        mksquashfs "$PKG" "$spk" -comp xz -b 256K -noappend -all-root -quiet
        echo "  -> $(basename "$spk"): $(du -h "$spk" | cut -f1) (terpasang $(numfmt --to=iec "$isz"))"
        touch "$stamp"
    )
}

# --------------------------------------------------------------------------
# Tool host bersama untuk resep (dibangun dari source upstream, checksum dipatok).
fetch_sum() { # fetch_sum URL SHA256 -> path
    local f; f=$(fetch "$1")
    echo "$2  $f" | sha256sum -c --quiet - >&2 || { echo "checksum salah: $f" >&2; exit 1; }
    echo "$f"
}
host_meson() {     # meson baru (python murni); bookworm hanya punya 1.0
    [ -f "$HOSTTOOLS/meson/meson.py" ] || unpack "$(fetch_sum "$MESON_URL" "$MESON_SHA256")" "$HOSTTOOLS/meson"
}
host_gperf() {
    [ -x "$HOSTTOOLS/bin/gperf" ] && return
    local d=$W/src/host-gperf
    unpack "$(fetch_sum "$GPERF_URL" "$GPERF_SHA256")" "$d"
    (cd "$d" && env -u CC -u CXX -u CFLAGS -u CXXFLAGS -u LDFLAGS ./configure --prefix="$HOSTTOOLS" >/dev/null \
        && make -j"$JOBS" >/dev/null && make install >/dev/null)
}
host_pyparsing() {
    if [ ! -d "$HOSTTOOLS/py/pyparsing" ]; then
        local d=$W/src/host-pyparsing
        unpack "$(fetch_sum "$PYPARSING_URL" "$PYPARSING_SHA256")" "$d"
        mkdir -p "$HOSTTOOLS/py" && cp -r "$d/pyparsing" "$HOSTTOOLS/py/"
    fi
    export PYTHONPATH=$HOSTTOOLS/py${PYTHONPATH:+:$PYTHONPATH}
}
# modul python murni dari sdist (Mesa: mako, markupsafe, yaml, packaging)
host_pymods() {
    local spec name url sha sub d
    for spec in "markupsafe $MARKUPSAFE_URL $MARKUPSAFE_SHA256 src/markupsafe" \
                "mako $MAKO_URL $MAKO_SHA256 mako" \
                "yaml $PYYAML_URL $PYYAML_SHA256 lib/yaml" \
                "packaging $PACKAGING_URL $PACKAGING_SHA256 src/packaging"; do
        set -- $spec; name=$1 url=$2 sha=$3 sub=$4
        [ -d "$HOSTTOOLS/py/$name" ] && continue
        d=$W/src/host-py-$name
        unpack "$(fetch_sum "$url" "$sha")" "$d"
        mkdir -p "$HOSTTOOLS/py" && cp -r "$d/$sub" "$HOSTTOOLS/py/$name"
        rm -rf "$d"
    done
    export PYTHONPATH=$HOSTTOOLS/py${PYTHONPATH:+:$PYTHONPATH}
}

# Rust host (rustc + cargo + std musl) di $HOSTTOOLS/rust. Program Rust untuk Senja dibangun
# dinamis terhadap musl Senja (-crt-static) agar bisa dlopen (libwayland, libEGL, ...).
host_rust() {
    local R=$HOSTTOOLS/rust
    . "$SRC/build/rust.sh"
    rust_install "$R"
    export PATH=$R/bin:$PATH CARGO_HOME=$W/cargo
    export CARGO_TARGET_X86_64_UNKNOWN_LINUX_MUSL_LINKER=$TC/bin/$TARGET-gcc
    export CARGO_TARGET_X86_64_UNKNOWN_LINUX_MUSL_RUSTFLAGS="-C target-feature=-crt-static -C link-arg=--sysroot=$TCSYS"
    export CC_x86_64_unknown_linux_musl=$TC/bin/$TARGET-gcc CXX_x86_64_unknown_linux_musl=$TC/bin/$TARGET-g++
    export AR_x86_64_unknown_linux_musl=$TC/bin/$TARGET-ar
}

# cargo_build PAKET... : bangun (release, Cargo.lock dipatuhi) untuk musl Senja dari $PWD
cargo_build() {
    host_rust
    env -u CC -u CXX -u AR -u CFLAGS -u CXXFLAGS -u LDFLAGS \
        PKG_CONFIG_ALLOW_CROSS=1 cargo build --release --locked --target x86_64-unknown-linux-musl \
        -j "$JOBS" $(printf -- '-p %s ' "$@")
}

# Library/tool native (mis. glib-compile-resources) dipasang resep di $NATIVE;
# meson menemukannya lewat pkg-config "native".
NATIVE=$HOSTTOOLS/native

meson_cross_file() {
    cat > "$W/meson-cross.ini" <<CROSS
[binaries]
c = '$TC/bin/$TARGET-gcc'
cpp = '$TC/bin/$TARGET-g++'
ar = '$TC/bin/$TARGET-ar'
strip = '$TC/bin/$TARGET-strip'
pkg-config = 'pkg-config'
[properties]
sys_root = '$TCSYS'
pkg_config_libdir = '$TCSYS/usr/lib/pkgconfig:$TCSYS/usr/share/pkgconfig'
needs_exe_wrapper = true
[host_machine]
system = 'linux'
cpu_family = 'x86_64'
cpu = 'x86_64'
endian = 'little'
CROSS
}

# meson_build [opsi...]: setup + build + install ke $PKG (cross ke musl), dari $PWD
meson_build() {
    host_meson
    meson_cross_file
    env -u PKG_CONFIG_SYSROOT_DIR -u PKG_CONFIG_LIBDIR -u PKG_CONFIG_PATH \
        -u CC -u CXX -u AR -u CFLAGS -u CXXFLAGS -u LDFLAGS PATH="$NATIVE/bin:$PATH" \
        python3 "$HOSTTOOLS/meson/meson.py" setup _build --cross-file "$W/meson-cross.ini" \
        --prefix=/usr --libdir=lib --sysconfdir=/etc --localstatedir=/var --buildtype=release \
        -Ddefault_library=shared -Dwrap_mode=nodownload \
        -Dbuild.pkg_config_path="$NATIVE/lib/pkgconfig:$NATIVE/share/pkgconfig" "$@"
    PATH="$NATIVE/bin:$PATH" ninja -C _build -j"$JOBS"
    PATH="$NATIVE/bin:$PATH" DESTDIR="$PKG" ninja -C _build install
}

# meson_native DIR [opsi...]: bangun source DIR untuk host, pasang ke $NATIVE
meson_native() {
    local d=$1; shift
    host_meson
    (cd "$d" && env -u PKG_CONFIG_SYSROOT_DIR -u PKG_CONFIG_LIBDIR -u CC -u CXX -u AR -u CFLAGS -u CXXFLAGS -u LDFLAGS \
        PKG_CONFIG_PATH="$NATIVE/lib/pkgconfig:$NATIVE/share/pkgconfig" PATH="$NATIVE/bin:$PATH" \
        python3 "$HOSTTOOLS/meson/meson.py" setup _native --prefix="$NATIVE" --libdir=lib --buildtype=release \
        -Dwrap_mode=nodownload -Dc_link_args="-Wl,-rpath,$NATIVE/lib" "$@" >/dev/null \
     && ninja -C _native -j"$JOBS" >/dev/null && ninja -C _native install >/dev/null)
}

# --------------------------------------------------------------------------
stage_index() {
    log "INDEX repo"
    # tanda tangan INDEX bersifat opsional: tanpa kunci, INDEX.tanda tangan tidak dibuat
    local havekey=0
    [ -f "$KEYDIR/spk.key" ] && havekey=1
    local tmp; tmp=$(mktemp -d)
    printf 'E:%s\n\n' "$(date -u +%s)" > "$REPO/INDEX.new"
    for f in "$REPO"/*.spk; do
        [ -e "$f" ] || continue
        unsquashfs -q -n -d "$tmp/x" "$f" .spk/info >/dev/null
        local i=$tmp/x/.spk/info
        g() { sed -n "s/^$1=//p" "$i"; }
        printf 'P:%s\nV:%s\nT:%s\nL:%s\nD:%s\nI:%s\nS:%s\nH:%s\nF:%s\n\n' \
            "$(g name)" "$(g version)" "$(g desc)" "$(g license)" "$(g deps)" "$(g size)" \
            "$(stat -c %s "$f")" "$(sha256sum "$f" | cut -d' ' -f1)" "$(basename "$f")" >> "$REPO/INDEX.new"
        rm -rf "$tmp/x"
    done
    rm -rf "$tmp"
    mv "$REPO/INDEX.new" "$REPO/INDEX"
    if [ "$havekey" = 1 ]; then
        openssl pkeyutl -sign -inkey "$KEYDIR/spk.key" -rawin -in "$REPO/INDEX" -out "$REPO/INDEX.sig"
        echo "  $(grep -c '^P:' "$REPO/INDEX") paket, ditandatangani"
    else
        rm -f "$REPO/INDEX.sig"
        echo "  $(grep -c '^P:' "$REPO/INDEX") paket, TANPA tanda tangan (kunci tidak ada)"
    fi
}

# --------------------------------------------------------------------------
cmd=${1:-}; shift || true
case "$cmd" in
    toolchain) stage_toolchain ;;
    keygen)    stage_keygen ;;
    build)     stage_toolchain; for p in "$@"; do build_one "$p"; done; stage_index ;;
    all)       stage_toolchain; for p in $(ls "$PORTS"); do build_one "$p"; done; stage_index ;;
    index)     stage_index ;;
    *) sed -n '2,10p' "$0"; exit 1 ;;
esac
