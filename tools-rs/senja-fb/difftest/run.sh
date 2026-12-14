#!/bin/bash
# Uji banding keluaran layar C vs Rust, di dalam kontainer build (make shell):
#   bash /src/tools-rs/senja-fb/difftest/run.sh [JUMLAH_SEED] [LANGKAH]
# Membangun libsenja_sde.a (fitur senja-fb, dengan pemeriksaan overflow), menautkan
# difftest.c dengan termcore.c dan dengan pustaka Rust, lalu membandingkan keluarannya.
set -eu
N=${1:-1000} STEPS=${2:-60}
[ "$N" -ge 1 ] 2>/dev/null || { echo "JUMLAH_SEED harus >= 1" >&2; exit 1; }
R=/work/hosttools/rust RT=x86_64-unknown-linux-musl CC=/work/tc/bin/x86_64-linux-musl-gcc
D=$(mktemp -d); trap 'rm -rf "$D"' EXIT
T=/src/tools-rs/senja-fb
mkdir -p $D/unwind
cp "$("$R/bin/rustc" --print sysroot)/lib/rustlib/$RT/lib/self-contained/libunwind.a" $D/unwind/
(cd /src/tools-rs && PATH=$R/bin:$PATH CARGO_HOME=/work/cargo CARGO_TARGET_DIR=$D/target \
    CARGO_PROFILE_RELEASE_OVERFLOW_CHECKS=true CARGO_PROFILE_RELEASE_DEBUG_ASSERTIONS=true \
    CARGO_TARGET_X86_64_UNKNOWN_LINUX_MUSL_LINKER=$CC \
    CARGO_TARGET_X86_64_UNKNOWN_LINUX_MUSL_RUSTFLAGS="-C link-self-contained=no -C target-feature=+crt-static -C relocation-model=static -L native=$D/unwind" \
    cargo build --release --locked --target $RT -p senja-sde --features senja-fb)
I="-I/src/desktop/src -idirafter /work/src/linux/usr/include -O2 -Wall"  # header drm/ dari kernel
$CC -static $I -o $D/dt_c $T/difftest/difftest.c /src/desktop/src/fb.c /src/desktop/src/gfx.c -lm
$CC -static $I -o $D/dt_rs $T/difftest/difftest.c $D/target/$RT/release/libsenja_sde.a $D/unwind/libunwind.a /src/desktop/src/gfx.c -lm
gcc -g -fsanitize=address,undefined -fno-sanitize-recover=all $I -o $D/dt_asan $T/difftest/difftest.c /src/desktop/src/fb.c /src/desktop/src/gfx.c -lm
fail=0
for s in $(seq 1 "$N"); do
    $D/dt_c "$s" "$STEPS" > $D/c.txt 2>&1
    $D/dt_rs "$s" "$STEPS" > $D/rs.txt 2>&1 || { echo "seed $s: Rust gagal (kode $?)"; fail=1; continue; }
    ASAN_OPTIONS=detect_leaks=1 $D/dt_asan "$s" "$STEPS" > $D/asan.txt 2>&1 || { echo "seed $s: ASan/UBSan pada C"; fail=1; }
    cmp -s $D/c.txt $D/asan.txt || { echo "seed $s: C (musl) != C (ASan)"; fail=1; }
    if ! cmp -s $D/c.txt $D/rs.txt; then
        echo "seed $s: BEDA"; diff $D/c.txt $D/rs.txt | head -6; fail=1
    fi
done
[ $fail = 0 ] && echo "difftest: $N seed x $STEPS langkah identik"
exit $fail
