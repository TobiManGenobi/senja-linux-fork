# Rust resmi (rustc + cargo + std gnu & musl), checksum dipatok di versions.sh.
# Dipakai build.sh (tools-rs) dan ports.sh (paket Rust); butuh fetch_sum dan $W.

# rust_install PREFIX : pasang toolchain ke PREFIX bila versinya belum $RUST_VER
rust_install() {
    local R=$1 d=$W/src/host-rust
    [ "$(cat "$R/.ver" 2>/dev/null)" = "$RUST_VER" ] && return
    rm -rf "$R" "$d"; mkdir -p "$d/rust" "$d/std"
    tar -xf "$(fetch_sum "$RUST_URL" "$RUST_SHA256")" -C "$d/rust" --strip-components=1
    tar -xf "$(fetch_sum "$RUST_STD_MUSL_URL" "$RUST_STD_MUSL_SHA256")" -C "$d/std" --strip-components=1
    "$d/rust/install.sh" --prefix="$R" --components=rustc,cargo,rust-std-x86_64-unknown-linux-gnu \
        --disable-ldconfig >/dev/null
    "$d/std/install.sh" --prefix="$R" --disable-ldconfig >/dev/null
    rm -rf "$d"
    echo "$RUST_VER" > "$R/.ver"
}

# rust_static CC SRCDIR TARGETDIR PAKET... : bangun biner statis musl (crt-static) dengan
# linker CC (non-PIE); dari std Rust hanya libunwind.a yang diambil, libc dari musl kita sendiri.
# RUST_FEATURES (opsional): fitur cargo untuk paket yang dibangun (mis. modul senja-sde).
rust_static() {
    local cc=$1 src=$2 out=$3 R=$W/hosttools/rust RT=x86_64-unknown-linux-musl; shift 3
    rust_install "$R"
    mkdir -p "$out/unwind"
    cp "$("$R/bin/rustc" --print sysroot)/lib/rustlib/$RT/lib/self-contained/libunwind.a" "$out/unwind/"
    (cd "$src" && env -u CC -u CXX -u AR -u CFLAGS -u LDFLAGS PATH="$R/bin:$PATH" CARGO_HOME="$W/cargo" \
        CARGO_TARGET_DIR="$out" CARGO_TARGET_X86_64_UNKNOWN_LINUX_MUSL_LINKER="$cc" \
        CARGO_TARGET_X86_64_UNKNOWN_LINUX_MUSL_RUSTFLAGS="-C link-self-contained=no -C target-feature=+crt-static -C relocation-model=static -L native=$out/unwind" \
        cargo build --release --locked --target "$RT" $(printf -- '-p %s ' "$@") \
        ${RUST_FEATURES:+--features "$RUST_FEATURES"} >&2)
    # harus benar-benar statis: tanpa interpreter ELF (musl-gcc tidak mengenal -static-pie)
    local p; for p in "$@"; do
        [ -f "$out/$RT/release/$p" ] || continue          # pustaka (staticlib): ditautkan oleh pemakainya
        ! readelf -l "$out/$RT/release/$p" | grep -q INTERP || { echo "rust_static: $p tidak statis" >&2; exit 1; }
    done
    echo "$out/$RT/release"
}
