#!/bin/bash
# Senja Linux - skrip build utama (dijalankan di dalam container build host).
#
#   build.sh [stage...]      stage: fetch musl busybox fonts desktop tools wifi devtools
#                                   rootfs kernel drivers iso all clean
#
# Setiap stage punya "stamp" sehingga build ulang hanya mengerjakan yang perlu.
set -euo pipefail

SRC=${SRC:-/src}
W=${WORK:-/work}
OUT=${OUT:-$SRC/out}
JOBS=${JOBS:-$(nproc)}
. "$SRC/build/versions.sh"

DL=$W/dl
SYSROOT=$W/sysroot          # musl + header kernel untuk meng-compile userland
ROOTFS=$W/rootfs            # isi filesystem distro (jadi initramfs)
MUSLCC=$SYSROOT/usr/bin/musl-gcc
STRIP=strip

mkdir -p "$DL" "$W/src" "$W/.stamps" "$OUT"

log()  { printf '\n\033[1;35m==> %s\033[0m\n' "$*"; }
have() { [ -f "$W/.stamps/$1" ]; }
mark() { touch "$W/.stamps/$1"; }

fetch() { # fetch URL [nama-file]
    local url=$1 f=$DL/${2:-$(basename "${1%%\?*}")}
    if [ ! -s "$f" ]; then
        # jaringan putus di tengah unduhan besar: ulangi dan lanjutkan dari posisi terakhir
        curl -fsSL --retry 6 --retry-delay 3 --retry-all-errors -C - -o "$f.part" "$url" >&2
        mv "$f.part" "$f"
    fi
    echo "$f"
}

unpack() { # unpack ARCHIVE DIRNAME  -> $W/src/DIRNAME (bersih)
    local a=$1 d=$W/src/$2
    rm -rf "$d"; mkdir -p "$d"
    tar -xf "$a" -C "$d" --strip-components=1
    echo "$d"
}

# --------------------------------------------------------------------------
stage_fetch() {
    log "Mengunduh source upstream"
    fetch_sum "$LINUX_URL" "$LINUX_SHA256" >/dev/null
    fetch_sum "$MUSL_URL" "$MUSL_SHA256" >/dev/null
    fetch_sum "$BUSYBOX_URL" "$BUSYBOX_SHA256" >/dev/null
    fetch_sum "$SYSLINUX_URL" "$SYSLINUX_SHA256" >/dev/null
    fetch_sum "$TCC_URL" "$TCC_SHA256" "tcc-${TCC_COMMIT}.tar.gz" >/dev/null
    fetch_sum "$MAKE_URL" "$MAKE_SHA256" >/dev/null
    fetch_sum "$LUA_URL" "$LUA_SHA256" >/dev/null
    fetch_sum "$MICROPY_URL" "$MICROPY_SHA256" >/dev/null
    fetch_sum "$FONT_UI_URL" "$FONT_UI_SHA256" ui-font.ttf >/dev/null
    fetch_sum "$FONT_MONO_URL" "$FONT_MONO_SHA256" mono-font.ttf >/dev/null
    fetch_sum "$FONT_UI_OFL_URL" "$FONT_UI_OFL_SHA256" Inter-OFL.txt >/dev/null
    fetch_sum "$FONT_MONO_OFL_URL" "$FONT_MONO_OFL_SHA256" JetBrainsMono-OFL.txt >/dev/null
    fetch_sum "$TWEETNACL_URL" "$TWEETNACL_SHA256" >/dev/null
    fetch_sum "$TWEETNACL_H_URL" "$TWEETNACL_H_SHA256" >/dev/null
    fetch_sum "$LIBNL_URL" "$LIBNL_SHA256" >/dev/null
    fetch_sum "$WPA_URL" "$WPA_SHA256" >/dev/null
    fetch_sum "$IW_URL" "$IW_SHA256" >/dev/null
    fetch_sum "$WIFI_OPENSSL_URL" "$WIFI_OPENSSL_SHA256" >/dev/null
    fetch_sum "$REGDB_URL" "$REGDB_SHA256" >/dev/null
}

# --------------------------------------------------------------------------
stage_musl() {
    have musl && return
    log "Linux headers + musl libc $MUSL_VER"
    local k; k=$(unpack "$DL/linux-$LINUX_VER.tar.xz" linux)
    make -C "$k" ARCH=x86_64 headers_install INSTALL_HDR_PATH="$SYSROOT/usr" >/dev/null
    local m; m=$(unpack "$DL/musl-$MUSL_VER.tar.gz" musl)
    (cd "$m" && ./configure --prefix="$SYSROOT/usr" --syslibdir="$SYSROOT/lib" >/dev/null \
        && make -j"$JOBS" >/dev/null && make install >/dev/null)
    mark musl
}

# --------------------------------------------------------------------------
apply_fragment() { # apply_fragment .config fragment
    local cfg=$1 frag=$2 line key
    while IFS= read -r line; do
        case "$line" in ''|'#'[!' ']*|'##'*) continue;; esac
        if [[ $line =~ ^#\ (CONFIG_[A-Za-z0-9_]+)\ is\ not\ set ]]; then key=${BASH_REMATCH[1]}
        elif [[ $line =~ ^(CONFIG_[A-Za-z0-9_]+)= ]]; then key=${BASH_REMATCH[1]}
        else continue; fi
        sed -i -e "/^$key=/d" -e "/^# $key is not set/d" "$cfg"
        echo "$line" >> "$cfg"
    done < "$frag"
}

stage_busybox() {
    have busybox && [ ! "$SRC/config/busybox.fragment" -nt "$W/.stamps/busybox" ] && return
    log "BusyBox $BUSYBOX_VER (static, musl)"
    local b; b=$(unpack "$DL/busybox-$BUSYBOX_VER.tar.bz2" busybox)
    make -C "$b" defconfig >/dev/null
    apply_fragment "$b/.config" "$SRC/config/busybox.fragment"
    set +o pipefail; yes '' | make -C "$b" oldconfig >/dev/null; set -o pipefail
    make -C "$b" -j"$JOBS" CC="$MUSLCC" HOSTCC=gcc >/dev/null
    rm -rf "$W/busybox-install"
    make -C "$b" CC="$MUSLCC" CONFIG_PREFIX="$W/busybox-install" install >/dev/null
    mark busybox
}

# --------------------------------------------------------------------------
stage_fonts() {
    have fonts-kern && return
    log "Font: Inter (UI) + JetBrains Mono (kode), di-subset agar kecil"
    # kerning (GPOS 'kern') dipertahankan untuk senja-font; hinting dibuat sendiri (autohinter)
    local f=$W/fonts; rm -rf "$f"; mkdir -p "$f"
    local uni="U+0020-007E,U+00A0-024F,U+0300-036F,U+2000-206F,U+20A0-20CF,U+2100-214F,U+2190-21FF,U+2200-22FF,U+2300-23FF,U+2460-24FF,U+2500-259F,U+25A0-25FF,U+2600-26FF,U+2700-27BF,U+E0A0-E0B3,U+FFFD"
    python3 -m fontTools.varLib.instancer -q "$DL/ui-font.ttf" wght=400 opsz=14 -o "$f/ui-r.ttf"
    python3 -m fontTools.varLib.instancer -q "$DL/ui-font.ttf" wght=600 opsz=14 -o "$f/ui-b.ttf"
    python3 -m fontTools.varLib.instancer -q "$DL/mono-font.ttf" wght=400 -o "$f/mono-r.ttf"
    python3 -m fontTools.varLib.instancer -q "$DL/mono-font.ttf" wght=700 -o "$f/mono-b.ttf"
    for n in ui-r ui-b mono-r mono-b; do
        python3 -m fontTools.subset "$f/$n.ttf" --unicodes="$uni" --layout-features='kern' --no-hinting \
            --desubroutinize --output-file="$f/$n.sub.ttf"
    done
    mv "$f/ui-r.sub.ttf"   "$f/Inter-Regular.ttf"
    mv "$f/ui-b.sub.ttf"   "$f/Inter-SemiBold.ttf"
    mv "$f/mono-r.sub.ttf" "$f/JetBrainsMono-Regular.ttf"
    mv "$f/mono-b.sub.ttf" "$f/JetBrainsMono-Bold.ttf"
    cp "$DL/Inter-OFL.txt" "$DL/JetBrainsMono-OFL.txt" "$f/"
    rm -f "$f"/ui-?.ttf "$f"/mono-?.ttf
    ls -la "$f"
    mark fonts-kern
}

# --------------------------------------------------------------------------
# --------------------------------------------------------------------------
# Wayland: sde menjadi compositor. libwayland-server + libffi statis (musl),
# kode protokol xdg, dan peta keyboard xkb (di-generate dengan alat host).
# Klien uji (wltest) ikut dibangun dengan libwayland-client.
fetch_sum() { # fetch_sum URL SHA256 [nama-file] -> path (checksum diperiksa)
    local f; f=$(fetch "$1" "${3:-}")
    echo "$2  $f" | sha256sum -c --quiet - >&2 || { echo "checksum salah: $f" >&2; exit 1; }
    echo "$f"
}

stage_wayland() {
    local D=$W/wl P=$W/wl/dep H=$W/wl/host G=$W/wl/gen
    local ver="$WAYLAND_VER-$WLPROTO_VER-$XKBCOMMON_VER-$XKBCONFIG_VER-$LIBFFI_VER-$MESON_VER-$LIBXCB_VER-$LIBXAU_VER-1"
    [ "$(cat "$D/.ver" 2>/dev/null)" = "$ver" ] && return
    log "Wayland $WAYLAND_VER, wayland-protocols $WLPROTO_VER, keymap xkb ($XKBCOMMON_VER / xkeyboard-config $XKBCONFIG_VER)"
    rm -rf "$D"; mkdir -p "$P" "$H" "$G"

    local f; f=$(unpack "$(fetch_sum "$LIBFFI_URL" "$LIBFFI_SHA256")" wl-libffi)
    (cd "$f" && CC="$MUSLCC" CFLAGS="-Os" ./configure --host=x86_64-linux-musl --prefix=/usr --libdir=/usr/lib \
        --disable-shared --enable-static --disable-docs --disable-multi-os-directory >/dev/null \
     && make -j"$JOBS" >/dev/null && make install DESTDIR="$P" >/dev/null)

    # wayland-scanner untuk host, lalu library statis untuk musl
    local w; w=$(unpack "$(fetch_sum "$WAYLAND_URL" "$WAYLAND_SHA256")" wayland)
    (cd "$w" && meson setup build-host --prefix="$H" --libdir=lib -Dlibraries=false -Dscanner=true \
        -Ddocumentation=false -Ddtd_validation=false -Dtests=false >/dev/null && ninja -C build-host install >/dev/null)
    cat > "$D/cross.txt" <<CROSS
[binaries]
c = '$MUSLCC'
ar = 'ar'
strip = 'strip'
pkgconfig = 'pkg-config'
[properties]
sys_root = '$P'
pkg_config_libdir = '$P/usr/lib/pkgconfig'
[host_machine]
system = 'linux'
cpu_family = 'x86_64'
cpu = 'x86_64'
endian = 'little'
CROSS
    (cd "$w" && meson setup build-musl --cross-file "$D/cross.txt" --prefix=/usr --libdir=lib \
        -Ddefault_library=static -Dscanner=false -Dlibraries=true -Ddocumentation=false -Dtests=false \
        -Dbuild.pkg_config_path="$H/lib/pkgconfig:$H/share/pkgconfig" >/dev/null \
     && ninja -C build-musl >/dev/null && DESTDIR="$P" ninja -C build-musl install >/dev/null)

    # kode protokol (server untuk sde, client untuk klien uji)
    local pr; pr=$(unpack "$(fetch_sum "$WLPROTO_URL" "$WLPROTO_SHA256")" wayland-protocols)
    local x n
    for x in "$w/protocol/wayland.xml" "$pr/stable/xdg-shell/xdg-shell.xml" \
             "$pr/unstable/xdg-decoration/xdg-decoration-unstable-v1.xml"; do
        n=$(basename "$x" .xml)
        [ "$n" = wayland ] || "$H/bin/wayland-scanner" private-code "$x" "$G/$n-protocol.c"
        "$H/bin/wayland-scanner" server-header "$x" "$G/$n-server-protocol.h"
        "$H/bin/wayland-scanner" client-header "$x" "$G/$n-client-protocol.h"
    done

    # peta keyboard (layout us) untuk klien: dibuat sekali di sini, dikirim sde lewat memfd
    local xc; xc=$(unpack "$(fetch_sum "$XKBCONFIG_URL" "$XKBCONFIG_SHA256")" xkeyboard-config)
    (cd "$xc" && meson setup build --prefix="$H" -Dxorg-rules-symlinks=false -Dnls=false >/dev/null \
     && ninja -C build install >/dev/null)
    local ms; ms=$(unpack "$(fetch_sum "$MESON_URL" "$MESON_SHA256")" meson-new)
    local xk; xk=$(unpack "$(fetch_sum "$XKBCOMMON_URL" "$XKBCOMMON_SHA256")" xkbcommon)
    (cd "$xk" && python3 "$ms/meson.py" setup build --prefix="$H" --libdir=lib -Denable-x11=false -Denable-wayland=false \
        -Denable-xkbregistry=false -Denable-docs=false -Denable-tools=true -Denable-bash-completion=false \
        -Dxkb-config-root="$H/share/xkeyboard-config-2" -Dx-locale-root="$H/share/X11/locale" >/dev/null \
     && ninja -C build xkbcli-compile-keymap >/dev/null)
    local root="$H/share/xkeyboard-config-2"; [ -d "$root" ] || root="$H/share/X11/xkb"
    "$xk/build/xkbcli-compile-keymap" --include "$root" --format 1 --rules evdev --model pc105 --layout us > "$G/keymap.xkb"
    grep -q 'xkb_keymap' "$G/keymap.xkb"
    { printf 'static const char KEYMAP_US[] =\n'; sed 's/\\/\\\\/g; s/"/\\"/g; s/^/"/; s/$/\\n"/' "$G/keymap.xkb"; echo ';'; } > "$G/keymap.h"

    # XCB statis: sde menjadi window manager untuk Xwayland
    local xp; xp=$(unpack "$(fetch_sum "$XORGPROTO_URL" "$XORGPROTO_SHA256")" xorgproto)
    (cd "$xp" && ./configure --prefix=/usr >/dev/null && make install DESTDIR="$P" >/dev/null)
    local xcp; xcp=$(unpack "$(fetch_sum "$XCBPROTO_URL" "$XCBPROTO_SHA256")" xcb-proto)
    (cd "$xcp" && ./configure --prefix=/usr PYTHON=python3 >/dev/null && make install DESTDIR="$P" >/dev/null)
    local xcbenv="PKG_CONFIG_PATH= PKG_CONFIG_LIBDIR=$P/usr/lib/pkgconfig:$P/usr/share/pkgconfig PKG_CONFIG_SYSROOT_DIR=$P"
    local xa; xa=$(unpack "$(fetch_sum "$LIBXAU_URL" "$LIBXAU_SHA256")" libxau)
    (cd "$xa" && env $xcbenv CC="$MUSLCC" CFLAGS="-Os" ./configure --host=x86_64-linux-musl --prefix=/usr \
        --disable-shared --enable-static >/dev/null && make -j"$JOBS" >/dev/null && make install DESTDIR="$P" >/dev/null)
    local xc2; xc2=$(unpack "$(fetch_sum "$LIBXCB_URL" "$LIBXCB_SHA256")" libxcb)
    local py; py=$(dirname "$(find "$P" -type d -name xcbgen | head -1)")
    (cd "$xc2" && env $xcbenv CC="$MUSLCC" CFLAGS="-Os" ./configure --host=x86_64-linux-musl --prefix=/usr \
        --disable-shared --enable-static --disable-devel-docs --without-doxygen >/dev/null \
     && make -j"$JOBS" XCBPROTO_XCBINCLUDEDIR="$P/usr/share/xcb" XCBPROTO_XCBPYTHONDIR="$py" >/dev/null \
     && make install DESTDIR="$P" XCBPROTO_XCBINCLUDEDIR="$P/usr/share/xcb" XCBPROTO_XCBPYTHONDIR="$py" >/dev/null)

    ls -la "$P/usr/lib/libwayland-server.a" "$P/usr/lib/libxcb.a" "$G/keymap.xkb"
    echo "$ver" > "$D/.ver"
}

stage_desktop() {
    stage_wayland
    log "Senja Desktop (sde)"
    # modul sde yang sudah ditulis ulang dalam Rust (tools-rs, API C yang sama) menggantikan
    # berkas C-nya; daftar: SDE_RS di versions.sh
    . "$SRC/build/rust.sh"
    local rs rslibs= m
    # semua modul dalam satu pustaka (senja-sde, satu salinan std); fitur = nama crate modul
    rs=$(RUST_FEATURES="$SDE_RS" rust_static "$MUSLCC" "$SRC/tools-rs" "$W/tools-rs" senja-sde)
    rslibs=$rs/libsenja_sde.a
    rm -f "$W/sde/sde"     # pilihan modul bisa berubah tanpa berkas C berubah: selalu tautkan ulang
    make -C "$SRC/desktop" CC="$MUSLCC" BUILD="$W/sde" WL="$W/wl" -j"$JOBS" \
        RUST_MODULES="$SDE_RS" RUST_LIBS="$rslibs $W/tools-rs/unwind/libunwind.a"
    # klien uji Wayland (tidak masuk rootfs; untuk pengujian compositor)
    local G=$W/wl/gen P=$W/wl/dep
    "$MUSLCC" -static -Os -Wall -I"$G" -I"$P/usr/include" -o "$W/wl/wltest" "$SRC/tools/wltest.c" \
        "$G/xdg-shell-protocol.c" "$G/xdg-decoration-unstable-v1-protocol.c" \
        "$P/usr/lib/libwayland-client.a" "$P/usr/lib/libffi.a" -lm
    strip "$W/wl/wltest"
    # klien uji X11 (untuk window manager Xwayland)
    "$MUSLCC" -static -Os -Wall -I"$P/usr/include" -o "$W/wl/xtest" "$SRC/tools/xtest.c" \
        "$P/usr/lib/libxcb.a" "$P/usr/lib/libXau.a"
    strip "$W/wl/xtest"
}

# --------------------------------------------------------------------------
# alat kecil milik Senja: spk-verify (tanda tangan ed25519 repo paket)
stage_tools() {
    log "spk-verify"
    local t=$W/tools; mkdir -p "$t"
    cp "$(fetch_sum "$TWEETNACL_URL" "$TWEETNACL_SHA256")" "$(fetch_sum "$TWEETNACL_H_URL" "$TWEETNACL_H_SHA256")" "$t/"
    "$MUSLCC" -static -Os -Wall -I"$t" -o "$t/spk-verify" "$SRC/tools/spk-verify.c" "$t/tweetnacl.c"
    strip "$t/spk-verify"
    "$MUSLCC" -static -Os -Wall -o "$t/senja-audio" "$SRC/tools/senja-audio.c" -lm
    strip "$t/senja-audio"
    "$MUSLCC" -static -Os -Wall -o "$t/senja-kexec" "$SRC/tools/senja-kexec.c"
    "$MUSLCC" -static -Os -Wall -o "$t/senja-mkgpt" "$SRC/tools/senja-mkgpt.c"
    "$MUSLCC" -static -Os -Wall -o "$t/senja-efiboot" "$SRC/tools/senja-efiboot.c"
    strip "$t/senja-kexec" "$t/senja-mkgpt" "$t/senja-efiboot"
    # versi Rust (tools-rs) menggantikan versi C yang setara; versi C tetap ada di $t/c untuk pembanding
    log "tools-rs"
    . "$SRC/build/rust.sh"
    local rs; rs=$(rust_static "$MUSLCC" "$SRC/tools-rs" "$W/tools-rs" $TOOLS_RS)
    mkdir -p "$t/c"
    for p in $TOOLS_RS; do
        # senja-elfprobe hanya punya versi Rust (tanpa versi C di tools/)
        if [ -e "$t/$p" ]; then mv "$t/$p" "$t/c/$p"; fi
        cp "$rs/$p" "$t/$p"
    done
    # stub runtime AppImage (diinstal ke /usr/share/senja oleh stage_rootfs)
    cp "$(fetch_sum "$APPIMAGE_RUNTIME_URL" "$APPIMAGE_RUNTIME_SHA256")" "$t/appimage-runtime"
    ls -la "$t/spk-verify" "$t/senja-audio" "$t/senja-kexec" "$t/senja-mkgpt" "$t/senja-efiboot" "$t/senja-elfprobe"
    stage_e2fs
}

# e2fsprogs: mke2fs, e2fsck, tune2fs statis (untuk senja-install dan pemeriksaan SENJA_DATA saat boot)
stage_e2fs() {
    local D=$W/e2fs
    [ -x "$D/sbin/e2fsck" ] && [ "$(cat "$D/.ver" 2>/dev/null)" = "$E2FS_VER" ] && return
    log "e2fsprogs $E2FS_VER (mke2fs, e2fsck, tune2fs)"
    local a; a=$(fetch_sum "$E2FS_URL" "$E2FS_SHA256")
    local e; e=$(unpack "$a" e2fsprogs)
    (cd "$e" && CC="$MUSLCC" CFLAGS="-Os" LDFLAGS="-static" ./configure --host=x86_64-linux-musl --prefix=/usr \
        --disable-nls --disable-elf-shlibs --disable-fuse2fs --disable-uuidd --disable-defrag --disable-debugfs \
        --disable-imager --disable-resizer --disable-e2initrd-helper --disable-fsck --disable-tdb \
        --enable-libuuid --enable-libblkid >/dev/null &&
        make -j"$JOBS" libs >/dev/null && make -C misc -j"$JOBS" mke2fs tune2fs >/dev/null &&
        make -C e2fsck -j"$JOBS" e2fsck >/dev/null)
    rm -rf "$D"; mkdir -p "$D/sbin"
    install -m755 "$e/misc/mke2fs" "$e/misc/tune2fs" "$e/e2fsck/e2fsck" "$D/sbin/"
    strip "$D"/sbin/*
    echo "$E2FS_VER" > "$D/.ver"
    ls -la "$D/sbin"
}

# --------------------------------------------------------------------------
# Wi-Fi: wpa_supplicant (WPA2/WPA3/enterprise) + wpa_cli + iw, statis dengan musl.
# libnl dan OpenSSL (libcrypto/libssl statis) hanya dipakai saat build.
stage_wifi() {
    local D=$W/wifi P=$W/wifi/dep
    [ -x "$D/usr/sbin/wpa_supplicant" ] && [ "$(cat "$D/.ver" 2>/dev/null)" = "$WPA_VER-$LIBNL_VER-$IW_VER" ] && return
    log "Wi-Fi: libnl $LIBNL_VER, OpenSSL $WIFI_OPENSSL_VER, wpa_supplicant $WPA_VER, iw $IW_VER"
    rm -rf "$D" "$W/wifi-dep"; mkdir -p "$P" "$D/usr/sbin"
    local CF="-Os -ffunction-sections -fdata-sections" LF="-static -Wl,--gc-sections"

    local l; l=$(unpack "$(fetch_sum "$LIBNL_URL" "$LIBNL_SHA256")" libnl)
    (cd "$l" && CC="$MUSLCC" CFLAGS="$CF" ./configure --prefix=/usr --disable-shared --enable-static \
        --disable-cli --disable-debug >/dev/null && make -j"$JOBS" >/dev/null && make install DESTDIR="$P" >/dev/null)

    local o; o=$(unpack "$(fetch_sum "$WIFI_OPENSSL_URL" "$WIFI_OPENSSL_SHA256")" wifi-openssl)
    (cd "$o" && CC="$MUSLCC" ./Configure linux-x86_64 --prefix=/usr --libdir=lib no-shared no-tests no-docs \
        no-engine no-module no-dso no-async no-afalgeng no-apps no-ssl3 no-weak-ssl-ciphers \
        no-quic no-cms no-ts no-srp no-ct no-comp no-sm2 no-sm3 no-sm4 no-idea \
        no-camellia no-seed no-aria no-whirlpool no-rc2 no-rc5 no-bf no-cast no-mdc2 no-siphash \
        no-dtls no-psk no-ec2m no-gost no-cmp no-ui-console no-docs $CF >/dev/null \
     && make -j"$JOBS" build_libs >/dev/null && make install_dev DESTDIR="$P" >/dev/null)

    local w; w=$(unpack "$(fetch_sum "$WPA_URL" "$WPA_SHA256")" wpa_supplicant)
    cat > "$w/wpa_supplicant/.config" <<'CFG'
CONFIG_DRIVER_NL80211=y
CONFIG_LIBNL32=y
CONFIG_CTRL_IFACE=y
CONFIG_BACKEND=file
CONFIG_TLS=openssl
CONFIG_SAE=y
CONFIG_OWE=y
CONFIG_IEEE80211R=y
CONFIG_IEEE8021X_EAPOL=y
CONFIG_EAP_MD5=y
CONFIG_EAP_MSCHAPV2=y
CONFIG_EAP_TLS=y
CONFIG_EAP_PEAP=y
CONFIG_EAP_TTLS=y
CONFIG_EAP_GTC=y
CONFIG_EAP_PWD=y
CONFIG_WPA_CLI_EDIT=y
CONFIG_ELOOP_EPOLL=y
CONFIG_DEBUG_FILE=y
CONFIG_NO_RANDOM_POOL=y
CONFIG_GETRANDOM=y
CFG
    make -C "$w/wpa_supplicant" -j"$JOBS" CC="$MUSLCC" LIBNL_INC="$P/usr/include/libnl3" \
        EXTRA_CFLAGS="$CF -I$P/usr/include" LDFLAGS="$LF -L$P/usr/lib" \
        LIBS="-lssl -lcrypto -lnl-genl-3 -lnl-3 -lpthread -lm" wpa_supplicant wpa_cli >/dev/null
    install -m755 "$w"/wpa_supplicant/{wpa_supplicant,wpa_cli} "$D/usr/sbin/"

    local i; i=$(unpack "$(fetch_sum "$IW_URL" "$IW_SHA256")" iw)
    make -C "$i" -j"$JOBS" CC="$MUSLCC" CFLAGS="$CF -I$P/usr/include/libnl3 -DCONFIG_LIBNL30" \
        LDFLAGS="$LF -L$P/usr/lib" NLLIBNAME=libnl-3.0 NL3xFOUND=Y \
        LIBS="-lnl-genl-3 -lnl-3" PKG_CONFIG=false >/dev/null
    install -m755 "$i/iw" "$D/usr/sbin/iw"
    strip "$D"/usr/sbin/*
    echo "$WPA_VER-$LIBNL_VER-$IW_VER" > "$D/.ver"
    cp -a "$P" "$W/wifi-dep"                  # untuk membangun hostapd uji
    ls -la "$D/usr/sbin"
}

# --------------------------------------------------------------------------
stage_devtools() {
    local D=$W/devtools
    mkdir -p "$D"
    if ! have tcc; then
        log "TinyCC (compiler C mini)"
        local t; t=$(unpack "$DL/tcc-$TCC_COMMIT.tar.gz" tcc)
        (cd "$t" && ./configure --prefix=/usr --cc="$MUSLCC" --config-musl \
            --extra-ldflags=-static \
            --sysincludepaths='{B}/include:/usr/include' \
            --libpaths='{B}:/usr/lib' --crtprefix=/usr/lib \
            --elfinterp=/lib/ld-musl-x86_64.so.1 >/dev/null \
         && make -j"$JOBS" XFLAGS-unx="-B$t -nostdinc -I$t/include -I$SYSROOT/usr/include" >/dev/null \
         && rm -rf "$D/tcc" && make DESTDIR="$D/tcc" install >/dev/null)
        rm -rf "$D/tcc/usr/share"
        mark tcc
    fi
    if ! have make; then
        log "GNU make $MAKE_VER"
        local m; m=$(unpack "$DL/make-$MAKE_VER.tar.gz" make)
        (cd "$m" && ./configure --prefix=/usr CC="$MUSLCC" LDFLAGS=-static \
            --disable-nls --without-guile >/dev/null && make -j"$JOBS" >/dev/null)
        install -Dm755 "$m/make" "$D/make/usr/bin/make"
        mark make
    fi
    if ! have lua; then
        log "Lua $LUA_VER"
        local l; l=$(unpack "$DL/lua-$LUA_VER.tar.gz" lua)
        make -C "$l/src" -j"$JOBS" CC="$MUSLCC -std=gnu99" MYCFLAGS=-DLUA_USE_LINUX \
            MYLIBS= MYLDFLAGS=-static a lua luac >/dev/null 2>&1 \
          || make -C "$l/src" CC="$MUSLCC -std=gnu99" MYCFLAGS=-DLUA_USE_POSIX \
               MYLIBS= MYLDFLAGS=-static lua luac
        install -Dm755 "$l/src/lua"  "$D/lua/usr/bin/lua"
        install -Dm755 "$l/src/luac" "$D/lua/usr/bin/luac"
        mark lua
    fi
    if ! have micropython; then
        log "MicroPython $MICROPY_VER"
        local p; p=$(unpack "$DL/micropython-$MICROPY_VER.tar.xz" micropython)
        make -C "$p/mpy-cross" -j1 >/dev/null
        make -C "$p/ports/unix" -j1 CC="$MUSLCC" LDFLAGS_EXTRA=-static \
            MICROPY_PY_FFI=0 MICROPY_PY_BTREE=0 MICROPY_PY_SSL=0 MICROPY_SSL_MBEDTLS=0 \
            MICROPY_USE_READLINE=1 >/dev/null
        install -Dm755 "$p/ports/unix/build-standard/micropython" "$D/micropython/usr/bin/micropython"
        mark micropython
    fi
}

# --------------------------------------------------------------------------
stage_rootfs() {
    log "Menyusun root filesystem"
    rm -rf "$ROOTFS"; mkdir -p "$ROOTFS"
    cd "$ROOTFS"
    mkdir -p bin sbin lib usr/bin usr/sbin usr/lib usr/share etc dev proc sys tmp run \
             root home mnt media var/log var/run var/tmp opt
    chmod 1777 tmp var/tmp; chmod 700 root
    cp -a "$W/busybox-install/." "$ROOTFS/"
    rm -f "$ROOTFS/linuxrc"
    # /init (dari rootfs/init) memindahkan sistem ke tmpfs lalu menjalankan /sbin/init

    # overlay konfigurasi milik Senja
    cp -a "$SRC/rootfs/." "$ROOTFS/"
    chmod +x "$ROOTFS"/init "$ROOTFS"/etc/init.d/* "$ROOTFS"/usr/bin/* "$ROOTFS"/usr/share/udhcpc/* 2>/dev/null || true

    cat > etc/os-release <<EOF
NAME="$DISTRO_NAME"
ID=$DISTRO_ID
VERSION_ID=$DISTRO_VERSION
BUILD_ID=$(date -u +%Y%m%d%H%M)
PRETTY_NAME="$DISTRO_NAME $DISTRO_VERSION"
HOME_URL="https://senja-linux.online"
EOF
    echo "$DISTRO_NAME $DISTRO_VERSION \\n \\l" > etc/issue
    # baris perintah bawaan kernel: senja-update tidak meneruskannya dua kali saat kexec
    mkdir -p etc/senja
    sed -n 's/^CONFIG_CMDLINE="\(.*\)"$/\1/p' "$SRC/config/kernel.fragment" > etc/senja/kernel-cmdline

    # desktop + font
    install -Dm755 "$W/sde/sde" usr/bin/sde
    install -Dm755 "$W/tools/spk-verify" usr/bin/spk-verify
    install -Dm755 "$W/tools/senja-audio" usr/bin/senja-audio
    install -Dm755 "$W/tools/senja-elfprobe" usr/bin/senja-elfprobe
    install -Dm755 "$W/tools/senja-kexec" usr/sbin/senja-kexec
    install -Dm755 "$W/tools/senja-mkgpt" usr/sbin/senja-mkgpt
    install -Dm755 "$W/tools/senja-efiboot" usr/sbin/senja-efiboot
    install -Dm644 "$W/tools/appimage-runtime" usr/share/senja/appimage-runtime
    for f in mke2fs tune2fs e2fsck; do rm -f "sbin/$f"; install -m755 "$W/e2fs/sbin/$f" "sbin/$f"; done
    ln -sf mke2fs sbin/mkfs.ext4; ln -sf e2fsck sbin/fsck.ext4; ln -sf tune2fs sbin/e2label
    # pubkey hanya diperlukan untuk pemverifikasi opsional; tanpa kunci, image tetap dibangun
    if [ ! -s etc/spk/senja.pub ] && [ -s "$SRC/.keys/spk.key" ]; then
        echo "rootfs/etc/spk/senja.pub kosong: jalankan 'ports.sh keygen'" >&2; exit 1
    fi
    mkdir -p usr/share/fonts/senja
    cp "$W"/fonts/*.ttf "$W"/fonts/*.txt usr/share/fonts/senja/

    # libc (untuk program yang dibuat di dalam Senja dengan tcc)
    mkdir -p usr/include usr/lib
    cp -a "$SYSROOT/usr/include/." usr/include/
    rm -rf usr/include/{drm,rdma,sound,video,xen,scsi,mtd,misc}
    cp -a "$SYSROOT"/usr/lib/*.a "$SYSROOT"/usr/lib/*.o usr/lib/
    cp -a "$SYSROOT/usr/lib/libc.so" usr/lib/libc.so
    ln -sf /usr/lib/libc.so lib/ld-musl-x86_64.so.1
    ln -sf /usr/lib/libc.so usr/bin/ldd

    # paket driver (modul + firmware GPU) dipasang di sini saat boot
    ln -sfn /mnt/drivers/modules lib/modules
    ln -sfn /mnt/drivers/firmware lib/firmware

    # tool coding
    for d in tcc make lua micropython; do cp -a "$W/devtools/$d/." "$ROOTFS/"; done
    ln -sf tcc usr/bin/cc
    ln -sf micropython usr/bin/python
    ln -sf micropython usr/bin/mpy

    # rapikan: strip semua ELF
    find "$ROOTFS" -type f \( -perm -u+x -o -name '*.so' \) -exec sh -c \
        'file -b "$1" | grep -q "^ELF" && strip --strip-unneeded "$1" 2>/dev/null || true' _ {} \;

    du -sh "$ROOTFS"
}

# --------------------------------------------------------------------------
stage_kernel() {
    log "Kernel Linux $LINUX_VER (+ initramfs tertanam)"
    local k=$W/src/linux
    [ -f "$k/Makefile" ] || k=$(unpack "$DL/linux-$LINUX_VER.tar.xz" linux)
    cat > "$W/initramfs.list" <<EOF
dir /dev 0755 0 0
nod /dev/console 0600 0 0 c 5 1
nod /dev/null 0666 0 0 c 1 3
nod /dev/tty0 0620 0 0 c 4 0
EOF
    if [ ! -f "$k/.config" ] || [ "$SRC/config/kernel.fragment" -nt "$k/.config" ]; then
        make -C "$k" ARCH=x86_64 tinyconfig >/dev/null
        cp "$SRC/config/kernel.fragment" "$W/kernel.fragment"
        echo "CONFIG_INITRAMFS_SOURCE=\"$ROOTFS $W/initramfs.list\"" >> "$W/kernel.fragment"
        (cd "$k" && KCONFIG_CONFIG=.config scripts/kconfig/merge_config.sh -m .config "$W/kernel.fragment" >/dev/null)
        make -C "$k" ARCH=x86_64 olddefconfig >/dev/null
        # periksa opsi penting benar-benar aktif
        local miss=0 opt
        while IFS= read -r opt; do
            [[ $opt =~ ^(CONFIG_[A-Za-z0-9_]+)=([ym])$ ]] || continue
            grep -q "^${BASH_REMATCH[1]}=${BASH_REMATCH[2]}" "$k/.config" || { echo "  ! tidak aktif: ${BASH_REMATCH[1]}=${BASH_REMATCH[2]}"; miss=1; }
        done < "$SRC/config/kernel.fragment"
        [ $miss = 0 ] || echo "  (opsi di atas tidak tersedia / tergantung opsi lain)"
    fi
    cp "$SRC/config/logo_senja_clut224.ppm" "$k/drivers/video/logo/logo_linux_clut224.ppm"
    # initramfs selalu dibangun ulang dari ROOTFS terbaru
    rm -f "$k/usr/initramfs_data.cpio" "$k"/usr/.initramfs_data.cpio.d
    make -C "$k" ARCH=x86_64 -j"$JOBS" bzImage modules 2>&1 | grep -E 'error|Error|warning: (unmet|override)' || true
    test -f "$k/arch/x86/boot/bzImage"
    test -f "$k/modules.order"
    cp "$k/arch/x86/boot/bzImage" "$W/vmlinuz"
    ls -la "$W/vmlinuz"
}

# --------------------------------------------------------------------------
# Paket driver: modul GPU + firmware yang dibutuhkannya, dalam satu squashfs.
# Di ISO "lengkap" berada di /senja/drivers.sqfs dan dipasang saat boot.
stage_drivers() {
    stage_wifi                                  # wpa_supplicant & iw ikut paket driver
    log "Paket driver: GPU, audio, Wi-Fi (modul + firmware + alat Wi-Fi)"
    local k=$W/src/linux P=$W/drvpack kver
    kver=$(make -s -C "$k" kernelrelease)
    rm -rf "$P"; mkdir -p "$P/root/modules"
    make -C "$k" ARCH=x86_64 INSTALL_MOD_PATH="$P/inst" INSTALL_MOD_STRIP=1 modules_install >/dev/null
    mv "$(find "$P/inst" -maxdepth 3 -type d -name "$kver" | head -1)" "$P/root/modules/$kver"
    rm -rf "$P/inst" "$P/root/modules/$kver"/{build,source}
    test -s "$P/root/modules/$kver/modules.alias"
    {   find "$P/root/modules" -name '*.ko' -exec modinfo -F firmware {} +
        # driver yang tidak mendaftarkan MODULE_FIRMWARE
        printf '%s\n' 'ath12k/WCN7850/hw2.0/*'
    } | sort -u > "$P/fw.list"
    python3 "$SRC/build/pick-firmware.py" "$W/src/linux-firmware" "$FIRMWARE_TAG" "$FIRMWARE_GIT" \
        "$P/fw.list" "$P/root/firmware" "$FIRMWARE_COMMIT"
    local r; r=$(fetch_sum "$REGDB_URL" "$REGDB_SHA256")
    tar -xJf "$r" -C "$P/root/firmware" --strip-components=1 --wildcards '*/regulatory.db' '*/regulatory.db.p7s'
    tar -xJOf "$r" --wildcards '*/LICENSE' > "$P/root/firmware/LICENSE.wireless-regdb"
    echo "  regulatory.db: wireless-regdb $REGDB_VER"
    echo "  modul: $(find "$P/root/modules" -name '*.ko' | wc -l) berkas, $(du -sh "$P/root/modules" | cut -f1)"
    # alat Wi-Fi hanya berguna bila ada driver Wi-Fi: tidak menambah ukuran ISO mini
    mkdir -p "$P/root/bin"
    cp "$W"/wifi/usr/sbin/* "$P/root/bin/"
    rm -f "$W/drivers.sqfs"
    mksquashfs "$P/root" "$W/drivers.sqfs" -comp xz -b 1M -noappend -all-root -quiet
    ls -la "$W/drivers.sqfs"
}

# --------------------------------------------------------------------------
# bundle_pkgs DIR: paket DEV_PKGS + dependensinya dari repo lokal ke DIR, dengan LIST untuk spk
bundle_pkgs() {
    local R=$W/repo/x86_64 D=$1 todo= seen= p
    rm -rf "$D"; mkdir -p "$D"
    field() { awk -v p="$1" -v f="$2" 'BEGIN { RS = ""; FS = "\n" } { for (i = 1; i <= NF; i++) if ($i == "P:" p) for (j = 1; j <= NF; j++) if (substr($j, 1, 2) == f ":") print substr($j, 3) }' "$R/INDEX"; }
    visit() {
        case " $seen " in *" $1 "*) return ;; esac
        seen="$seen $1"
        [ -n "$(field "$1" P)" ] || { echo "paket dev tidak ada di repo: $1" >&2; return 1; }
        local d; for d in $(field "$1" D); do visit "$d" || return 1; done
        todo="$todo $1"
    }
    for p in $DEV_PKGS; do visit "$p" || return 1; done
    : > "$D/LIST"
    for p in $todo; do
        local f; f=$(field "$p" F)
        cp "$R/$f" "$D/$f"
        echo "$p $(field "$p" V) $f $(field "$p" D)" >> "$D/LIST"
    done
    cp "$D/LIST" "$OUT/dev-pkgs.list"            # package.sh: source paket-paket ini ikut dirilis
    echo "ISO dev: $(echo $todo | wc -w) paket, $(du -sh "$D" | cut -f1)"
}

stage_iso() {
    log "Membuat ISO hybrid (BIOS + UEFI)"
    local s=$W/src/syslinux
    [ -f "$s/bios/core/isolinux.bin" ] || s=$(unpack "$DL/syslinux-$SYSLINUX_VER.tar.xz" syslinux)
    local I=$W/iso; rm -rf "$I"; mkdir -p "$I/boot/isolinux" "$I/EFI/BOOT"
    cp "$W/vmlinuz" "$I/boot/vmlinuz"
    cp "$s/bios/core/isolinux.bin" "$s/bios/com32/elflink/ldlinux/ldlinux.c32" "$I/boot/isolinux/"
    cp "$SRC/iso/isolinux.cfg" "$I/boot/isolinux/"

    # UEFI: kernel dengan EFI stub langsung dipakai sebagai BOOTX64.EFI
    local efi=$W/efi.img sz
    sz=$(( $(stat -c %s "$W/vmlinuz") / 1024 + 512 ))
    rm -f "$efi"; mkfs.vfat -C -n SENJAEFI "$efi" "$sz" >/dev/null
    mmd -i "$efi" ::/EFI ::/EFI/BOOT
    mcopy -i "$efi" "$W/vmlinuz" ::/EFI/BOOT/BOOTX64.EFI
    cp "$efi" "$I/boot/efi.img"

    mkiso() {
        xorriso -as mkisofs -quiet -o "$1" -V SENJA -J -R \
            -isohybrid-mbr "$s/bios/mbr/isohdpfx.bin" \
            -c boot/isolinux/boot.cat -b boot/isolinux/isolinux.bin \
            -no-emul-boot -boot-load-size 4 -boot-info-table \
            -eltorito-alt-boot -e boot/efi.img -no-emul-boot -isohybrid-gpt-basdat \
            "$I"
    }
    # mini: tanpa paket driver (untuk VM & paket portable)
    mkiso "$OUT/senja-$DISTRO_VERSION-x86_64-mini.iso"
    # lengkap: + driver GPU asli & firmware (untuk PC/laptop)
    if [ -f "$W/drivers.sqfs" ]; then
        mkdir -p "$I/senja"; cp "$W/drivers.sqfs" "$I/senja/drivers.sqfs"
        mkiso "$OUT/senja-$DISTRO_VERSION-x86_64.iso"
        # dev: + paket programmer bawaan (file .spk yang sama dengan repo yang ditandatangani)
        if [ -f "$W/repo/x86_64/INDEX" ]; then
            bundle_pkgs "$I/senja/pkgs" && mkiso "$OUT/senja-$DISTRO_VERSION-x86_64-dev.iso"
            rm -rf "$I/senja/pkgs"
        fi
    fi
    cp "$W/vmlinuz" "$OUT/vmlinuz"
    ls -la "$OUT"
}

# --------------------------------------------------------------------------
run_stage() {
    case "$1" in
        fetch)    stage_fetch ;;
        musl)     stage_musl ;;
        busybox)  stage_busybox ;;
        fonts)    stage_fonts ;;
        desktop)  stage_desktop ;;
        tools)    stage_tools ;;
        wifi)     stage_wifi ;;
        wayland)  stage_wayland ;;
        devtools) stage_devtools ;;
        rootfs)   stage_rootfs ;;
        kernel)   stage_kernel ;;
        drivers)  stage_drivers ;;
        iso)      stage_iso ;;
        all)      for s in fetch musl busybox fonts desktop tools wifi devtools rootfs kernel drivers iso; do run_stage $s; done ;;
        clean)    rm -rf "${W:?}/rootfs" "${W:?}/sde" "${W:?}/iso" "${W:?}/src" "${W:?}/.stamps" "${OUT:?}"/*.iso ;;
        *) echo "stage tidak dikenal: $1" >&2; exit 1 ;;
    esac
}

[ $# -gt 0 ] || set -- all
for st in "$@"; do run_stage "$st"; done
