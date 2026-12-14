# Versi upstream yang dipakai. Semua komponen dibangun dari source aslinya.
DISTRO_NAME="Senja Linux"
DISTRO_ID="senja"
DISTRO_VERSION="0.1"

LINUX_VER=6.18.66
LINUX_URL=https://cdn.kernel.org/pub/linux/kernel/v6.x/linux-${LINUX_VER}.tar.xz

MUSL_VER=1.2.6
MUSL_URL=https://musl.libc.org/releases/musl-${MUSL_VER}.tar.gz

BUSYBOX_VER=1.37.0
BUSYBOX_URL=https://busybox.net/downloads/busybox-${BUSYBOX_VER}.tar.bz2

SYSLINUX_VER=6.03
SYSLINUX_URL=https://mirrors.edge.kernel.org/pub/linux/utils/boot/syslinux/syslinux-${SYSLINUX_VER}.tar.xz

TCC_COMMIT=79ba990875c3c316f8cd06672896063e38f40887
TCC_URL=https://repo.or.cz/tinycc.git/snapshot/${TCC_COMMIT}.tar.gz

MAKE_VER=4.4.1
MAKE_URL=https://ftp.gnu.org/gnu/make/make-${MAKE_VER}.tar.gz

LUA_VER=5.4.9
LUA_URL=https://www.lua.org/ftp/lua-${LUA_VER}.tar.gz

MICROPY_VER=1.29.0
MICROPY_URL=https://github.com/micropython/micropython/releases/download/v${MICROPY_VER}/micropython-${MICROPY_VER}.tar.xz

# mke2fs / e2fsck / tune2fs untuk senja-install (ext4 ber-journal, diperiksa saat boot)
E2FS_VER=1.47.4
E2FS_URL=https://mirrors.edge.kernel.org/pub/linux/kernel/people/tytso/e2fsprogs/v${E2FS_VER}/e2fsprogs-${E2FS_VER}.tar.xz
E2FS_SHA256=fd5bf388cbdbe006a3d3b318d983b2948382440acc85a87f1e7d108653e8db0b

# Firmware GPU (hanya berkas yang diminta driver yang ikut, lihat stage_drivers)
FIRMWARE_TAG=20261124
FIRMWARE_GIT=https://git.kernel.org/pub/scm/linux/kernel/git/firmware/linux-firmware.git
# regulatory.db (aturan frekuensi Wi-Fi per negara) tidak ada di linux-firmware
REGDB_VER=2026.09.03
REGDB_URL=https://mirrors.edge.kernel.org/pub/software/network/wireless-regdb/wireless-regdb-${REGDB_VER}.tar.xz
REGDB_SHA256=b22e0901227b820cd1c280abe681a15b773a5103a5e10dc442e94ebb34cbf58d

# QEMU untuk paket portable Windows (build resmi Stefan Weil, GPLv2)
QEMU_WIN_URL=https://qemu.weilnetz.de/w64/qemu-w64-setup-20261202.exe

# Font (SIL Open Font License), diambil dari repo google/fonts lalu di-subset
FONT_UI_URL="https://github.com/google/fonts/raw/main/ofl/inter/Inter%5Bopsz,wght%5D.ttf"
FONT_MONO_URL="https://github.com/google/fonts/raw/main/ofl/jetbrainsmono/JetBrainsMono%5Bwght%5D.ttf"

# Toolchain untuk paket spk (cross-compiler GCC -> x86_64-linux-musl)
BINUTILS_VER=2.47
BINUTILS_URL=https://ftp.gnu.org/gnu/binutils/binutils-${BINUTILS_VER}.tar.xz
GCC_VER=15.3.0
GCC_URL=https://ftp.gnu.org/gnu/gcc/gcc-${GCC_VER}/gcc-${GCC_VER}.tar.xz

# ed25519 (TweetNaCl, public domain) untuk verifikasi tanda tangan repo spk
TWEETNACL_URL=https://tweetnacl.cr.yp.to/20140427/tweetnacl.c
TWEETNACL_H_URL=https://tweetnacl.cr.yp.to/20140427/tweetnacl.h

# Wi-Fi (di ISO dasar: harus bisa tersambung sebelum memasang paket apa pun)
LIBNL_VER=3.12.0
LIBNL_URL=https://github.com/thom311/libnl/releases/download/libnl3_12_0/libnl-${LIBNL_VER}.tar.gz
WPA_VER=2.12.1
WPA_URL=https://w1.fi/releases/wpa_supplicant-${WPA_VER}.tar.gz
HOSTAPD_URL=https://w1.fi/releases/hostapd-${WPA_VER}.tar.gz   # hanya untuk uji (mac80211_hwsim)
IW_VER=6.17
IW_URL=https://www.kernel.org/pub/software/network/iw/iw-${IW_VER}.tar.xz
WIFI_OPENSSL_VER=3.5.10
WIFI_OPENSSL_URL=https://github.com/openssl/openssl/releases/download/openssl-${WIFI_OPENSSL_VER}/openssl-${WIFI_OPENSSL_VER}.tar.gz

# Wayland untuk Senja Desktop (compositor): libwayland-server statis + protokol xdg,
# peta keyboard xkb di-generate dari libxkbcommon + xkeyboard-config (alat host saja)
WAYLAND_VER=1.26.0
WAYLAND_URL=https://gitlab.freedesktop.org/wayland/wayland/-/releases/${WAYLAND_VER}/downloads/wayland-${WAYLAND_VER}.tar.xz
WAYLAND_SHA256=64176eaa46e4969903e286f8e5ef8331affc17fdf03ac9b58381d2b23162b7a3
WLPROTO_VER=1.50
WLPROTO_URL=https://gitlab.freedesktop.org/wayland/wayland-protocols/-/releases/${WLPROTO_VER}/downloads/wayland-protocols-${WLPROTO_VER}.tar.xz
WLPROTO_SHA256=4460c20cfcf68b994a5ee206ed15fc19ad312f16c96075186e83b0e3f4aa48a5
XKBCOMMON_VER=1.13.2
XKBCOMMON_URL=https://github.com/xkbcommon/libxkbcommon/archive/refs/tags/xkbcommon-${XKBCOMMON_VER}.tar.gz
XKBCOMMON_SHA256=acc4d5f7c3cbba5f9f8d08d8bdbeede84ecede46792f47929aa9321873385528
XKBCONFIG_VER=2.48
XKBCONFIG_URL=https://www.x.org/releases/individual/data/xkeyboard-config/xkeyboard-config-${XKBCONFIG_VER}.tar.xz
XKBCONFIG_SHA256=b77041324f0109f77161ee43743fe04baa485866af8460d31e476ad3f7648fd5
LIBFFI_VER=3.8.3
LIBFFI_URL=https://github.com/libffi/libffi/releases/download/v${LIBFFI_VER}/libffi-${LIBFFI_VER}.tar.gz
LIBFFI_SHA256=ec4eced49619165c5a18a66b00a0a501250e74eb1b0e7b6547c8beabf95a98e2

# XCB statis untuk window manager X11 di sde (Xwayland sendiri datang lewat paket spk)
XORGPROTO_VER=2026.1
XORGPROTO_URL=https://www.x.org/releases/individual/proto/xorgproto-${XORGPROTO_VER}.tar.xz
XORGPROTO_SHA256=f9bfe4a9ed8c8ab9d2a3b0d49797f046052dadd06b7a8b45dbffaffb137e8290
XCBPROTO_VER=1.17.0
XCBPROTO_URL=https://www.x.org/releases/individual/proto/xcb-proto-${XCBPROTO_VER}.tar.xz
XCBPROTO_SHA256=2c1bacd2110f4799f74de6ebb714b94cf6f80fb112316b1219480fd22562148c
LIBXAU_VER=1.0.12
LIBXAU_URL=https://www.x.org/releases/individual/lib/libXau-${LIBXAU_VER}.tar.xz
LIBXAU_SHA256=74d0e4dfa3d39ad8939e99bda37f5967aba528211076828464d2777d477fc0fb
LIBXCB_VER=1.17.0
LIBXCB_URL=https://www.x.org/releases/individual/lib/libxcb-${LIBXCB_VER}.tar.xz
LIBXCB_SHA256=599ebf9996710fea71622e6e184f3a8ad5b43d0e5fa8c4e407123c88a59a6d55

# meson baru (python murni) hanya untuk libxkbcommon (butuh meson >= 1.4; bookworm 1.0.1)
MESON_VER=1.12.1
MESON_URL=https://files.pythonhosted.org/packages/f9/c9/8c9983f4f3d9c4e22fd76bcf8cd053e4472aefae45fd044669b6daa34b53/meson-$MESON_VER.tar.gz
MESON_SHA256=ab0a6ca09f8ef70c564c8241fb5a23957886a0b53fb58412b5e07eaf07dba743

# tool host untuk paket berbasis meson/GNOME (dibangun dari source ke $HOSTTOOLS)
GPERF_VER=3.3
GPERF_URL=https://ftp.gnu.org/gnu/gperf/gperf-$GPERF_VER.tar.gz
GPERF_SHA256=fd87e0aba7e43ae054837afd6cd4db03a3f2693deb3619085e6ed9d8d9604ad8
PYPARSING_VER=3.3.3
PYPARSING_URL=https://files.pythonhosted.org/packages/e4/11/b213bebff182584360cb8d17c72c1677fec5c5c228de439e63bcf8ab1c8f/pyparsing-$PYPARSING_VER.tar.gz
PYPARSING_SHA256=928ae7e20211f3b6f3915a72f06a0cfd29ab9d24279dd6346b6b1a7146397d36
# modul Python host untuk membangun Mesa (python murni dari sdist; tidak ikut ke sistem)
MAKO_URL=https://files.pythonhosted.org/packages/5a/09/e07c4b5579a79f4b16f8d4f29f6c54514ac787c4ad506b8c4f28a0e6b0bf/mako-1.4.3.tar.gz
MAKO_SHA256=cd6537fe88d5fec315c55c2f8529bc4ce7a9a352ad7db3eeaa6a66e2dd4ec37a
MARKUPSAFE_URL=https://files.pythonhosted.org/packages/38/9b/e422a865e1d5d57d0e509b4e0bf1c1a70a7f6382c29a5aa428df994c8bc8/markupsafe-3.0.4.tar.gz
MARKUPSAFE_SHA256=2e9ad7dd851bf45fab9f75cbff4cb493fee9979e8d8c7c9c3ee119022518edd6
PYYAML_URL=https://files.pythonhosted.org/packages/76/b8/c0b780928e2fb1c87e9e375818c6f121da2398b071012d1747be300b83f4/pyyaml-6.0.4.tar.gz
PYYAML_SHA256=e24bf71af8a432d7808fabff134d38dfe16d3cbb41f2873bb4b1e42422de0a1a
PACKAGING_URL=https://files.pythonhosted.org/packages/c3/75/ffb1dc0ed12352139fb4ca0e3fde4325a23e3d0f3f40efe89717bc4f557b/packaging-26.4.tar.gz
PACKAGING_SHA256=c4b671c41ddb9bf26e543c37723610d28fb6bf7affc4da17cf048d419d2c062a

# Rust (rustc + cargo dari rilis resmi, tanda tangan GPG Rust diperiksa saat dipatok) - tool host
# untuk port Rust (WordCraft, GridCraft) dan alat Senja yang ditulis ulang ke Rust
RUST_VER=1.100.1
RUST_URL=https://static.rust-lang.org/dist/rust-$RUST_VER-x86_64-unknown-linux-gnu.tar.xz
RUST_SHA256=cf0d1dc00dbccc0bc63ec0bdb3da8bafe3e969cb3fbfa36dc5e6205467a50fea
RUST_STD_MUSL_URL=https://static.rust-lang.org/dist/rust-std-$RUST_VER-x86_64-unknown-linux-musl.tar.xz
RUST_STD_MUSL_SHA256=077a34ee391534782ff4b33e7d47f9517f694b92ae7c60e2a8526cce043da8ad

# ISO edisi dev: paket programmer yang langsung terpasang (dependensinya ikut otomatis)
DEV_PKGS="git curl nodejs python vim nano tmux htop llama-cpp wordcraft gridcraft wordcraft-cli flatpak xwayland"

# alat sistem yang sudah ditulis ulang dalam Rust (tools-rs/) dan menggantikan versi C-nya
TOOLS_RS="senja-mkgpt senja-kexec senja-efiboot spk-verify senja-audio"
# modul Senja Desktop yang sudah dalam Rust: crate tools-rs/senja-NAMA menggantikan desktop/src/NAMA.c
SDE_RS="senja-mixer senja-termcore senja-font senja-gfx senja-input senja-fb"
