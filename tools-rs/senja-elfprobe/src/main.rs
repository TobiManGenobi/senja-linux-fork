//! senja-elfprobe - cari offset squashfs tertanam dan periksa cara payload dijalankan.
//!
//!   senja-elfprobe offset BERKAS
//!   senja-elfprobe probe DIREKTORI_PAYLOAD [JALUR_ENTRY_RELATIF]
//!   senja-elfprobe verneed BERKAS
//!
//! `offset` memindai berkas secara mengalir (potongan 64 KiB, hanya 64 MiB
//! pertama) mencari superblock squashfs yang masuk akal, lalu mencetak
//! `offset=<O>` untuk kandidat valid pertama.
//! `probe` memeriksa entry payload (bawaan `AppRun`): apakah ia biner ELF64
//! atau skrip, interpreter dinamis apa yang diminta, dan apakah loader
//! glibc-nya dibawa payload sendiri (bundled), aman dijalankan langsung
//! (direct, biner statis/musl), atau harus lewat namespace (namespace).
//! `verneed` memindai berkas ELF (maks 64 MiB pertama) mencari string
//! `GLIBC_<mayor>.<minor>` dan `GLIBCXX_<mayor>.<minor>.<patch>`, lalu
//! mencetak versi maksimumnya (`maxglibc=`, `maxglibcxx=`), atau `none`
//! bila tak ditemukan.
//!
//! Keluar 0 bila berhasil, 1 bila squashfs tidak ditemukan (mode `offset`)
//! atau berkas bukan ELF (mode `verneed`),
//! 2 bila pemakaian salah atau berkas yang diminta tidak ada.
use std::fs::File;
use std::io::{Read, Seek, SeekFrom};
use std::path::{Component, Path, PathBuf};
use std::process::ExitCode;

/// Ukuran potongan baca saat memindai offset.
const UKURAN_POTONGAN: usize = 64 * 1024;
/// Hanya kandidat pada 64 MiB pertama berkas yang diterima.
const BATAS_PINDAI: u64 = 64 * 1024 * 1024;
/// Tumpang-tindih jendela antar potongan: kandidat yang terpotong di batas
/// potongan tetap terlihat utuh di potongan berikutnya.
const TUMPANG_TINDIH: usize = 96;
/// Superblock squashfs yang dibutuhkan (tata letak squashfs_fs.h):
/// magic @0, block_size u32 @12, block_log u16 @22, s_major u16 @28,
/// bytes_used u64 @40 — jadi 48 byte dari awal superblock.
const PANJANG_SUPERBLOCK: usize = 48;
const MAGIC_SQUASHFS: &[u8; 4] = b"hsqs";
const MAGIC_ELF: &[u8; 4] = b"\x7fELF";
/// Batas panjang string PT_INTERP yang dibaca.
const MAKS_INTERP: u64 = 4096;
/// Batas teks skrip yang dibaca saat memindai kata per kata.
const MAKS_SKRIP: u64 = 1024 * 1024;

/// `true` bila buf[pos..] adalah kandidat superblock squashfs yang masuk akal:
/// magic `hsqs`, s_major == 4 (@28), block_log 12..=20 (@22), block_size
/// pangkat dua 4096..=1MiB (@12), dan bytes_used tidak melebihi ukuran
/// berkas. Pemanggil menjamin ada PANJANG_SUPERBLOCK byte tersisa.
fn kandidat_valid(buf: &[u8], pos: usize, ukuran_berkas: u64) -> bool {
    if buf.len() < pos + PANJANG_SUPERBLOCK || &buf[pos..pos + 4] != MAGIC_SQUASHFS {
        return false;
    }
    let block_size = u32::from_le_bytes(buf[pos + 12..pos + 16].try_into().unwrap());
    let block_log = u16::from_le_bytes(buf[pos + 22..pos + 24].try_into().unwrap());
    let s_major = u16::from_le_bytes(buf[pos + 28..pos + 30].try_into().unwrap());
    let bytes_used = u64::from_le_bytes(buf[pos + 40..pos + 48].try_into().unwrap());
    s_major == 4
        && (12..=20).contains(&block_log)
        && (4096..=1024 * 1024).contains(&block_size)
        && block_size.is_power_of_two()
        && bytes_used <= ukuran_berkas
}

/// Cari offset superblock squashfs valid pertama dalam aliran `r`.
/// Membaca potongan 64 KiB dengan jendela tumpang-tindih 96 byte, dan hanya
/// mempertimbangkan kandidat pada 64 MiB pertama. `ukuran_berkas` dipakai
/// untuk menolak bytes_used yang melebihi isi berkas.
fn cari_offset<R: Read>(r: R, ukuran_berkas: u64) -> Option<u64> {
    // Beri ruang membaca header kandidat tepat di batas 64 MiB.
    let mut pembaca = r.take(BATAS_PINDAI + TUMPANG_TINDIH as u64);
    let mut jendela: Vec<u8> = Vec::with_capacity(UKURAN_POTONGAN + TUMPANG_TINDIH);
    let mut awal_jendela: u64 = 0;
    // Kandidat mulai dicari dari offset absolut ini (yang belum diperiksa tuntas).
    let mut dicari_dari: u64 = 0;
    let mut potongan = vec![0u8; UKURAN_POTONGAN];
    loop {
        let n = match pembaca.read(&mut potongan) {
            Ok(0) => break,
            Ok(n) => n,
            Err(_) => break,
        };
        jendela.extend_from_slice(&potongan[..n]);
        let akhir_jendela = awal_jendela + jendela.len() as u64;
        let mulai = dicari_dari.max(awal_jendela);
        let mut pos = mulai;
        while pos + 4 <= akhir_jendela {
            let rel = (pos - awal_jendela) as usize;
            if &jendela[rel..rel + 4] == MAGIC_SQUASHFS {
                if rel + PANJANG_SUPERBLOCK > jendela.len() {
                    // Kepala superblock terpotong: tunggu potongan berikutnya.
                    break;
                }
                if kandidat_valid(&jendela, rel, ukuran_berkas) {
                    return if pos < BATAS_PINDAI { Some(pos) } else { None };
                }
            }
            pos += 1;
        }
        dicari_dari = pos;
        // Pertahankan hanya 96 byte terakhir sebagai tumpang-tindih, supaya
        // kandidat yang melintasi batas potongan tidak hilang.
        let sisa_dari = akhir_jendela.saturating_sub(TUMPANG_TINDIH as u64);
        if sisa_dari > awal_jendela {
            let buang = (sisa_dari - awal_jendela) as usize;
            jendela.drain(..buang);
            awal_jendela = sisa_dari;
        }
    }
    None
}

/// Cara sebuah entry payload akhirnya dijalankan.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
enum Mode {
    /// Biner statis atau memakai loader musl: bisa langsung dijalankan.
    Direct,
    /// Loader glibc dibawa payload sendiri.
    Bundled,
    /// Loader glibc dari sistem host: perlu namespace.
    Namespace,
    /// Tidak dapat ditentukan (skrip tanpa kandidat ELF).
    Unknown,
}

impl Mode {
    fn sebagai_str(self) -> &'static str {
        match self {
            Mode::Direct => "direct",
            Mode::Bundled => "bundled",
            Mode::Namespace => "namespace",
            Mode::Unknown => "unknown",
        }
    }
}

/// Hasil pemeriksaan satu entry payload.
#[derive(Debug, Clone, PartialEq, Eq)]
struct HasilProbe {
    /// `elf` bila entry sendiri ELF64 little-endian, `script` selain itu.
    elf: bool,
    /// String PT_INTERP, atau None bila tak ada.
    interp: Option<String>,
    mode: Mode,
}

/// Baca sampai `n` byte pertama berkas (lebih pendek bila berkasnya pendek).
fn baca_awal(jalur: &Path, n: usize) -> Vec<u8> {
    let Ok(mut f) = File::open(jalur) else {
        return Vec::new();
    };
    let mut buf = vec![0u8; n];
    let mut terisi = 0;
    while terisi < n {
        match f.read(&mut buf[terisi..]) {
            Ok(0) => break,
            Ok(k) => terisi += k,
            Err(_) => break,
        }
    }
    buf.truncate(terisi);
    buf
}

/// `true` bila byte awal adalah magic ELF64 little-endian.
fn elf64_awal(awal: &[u8]) -> bool {
    awal.len() >= 6 && &awal[..4] == MAGIC_ELF && awal[4] == 2 && awal[5] == 1
}

/// Baca string PT_INTERP dari ELF64 yang sedang terbuka (posisi bebas).
/// Mengembalikan None bila tak ada program header PT_INTERP yang terbaca.
fn baca_interp(f: &mut File) -> Option<String> {
    let mut kepala = [0u8; 64];
    f.seek(SeekFrom::Start(0)).ok()?;
    f.read_exact(&mut kepala).ok()?;
    if !elf64_awal(&kepala) {
        return None;
    }
    let phoff = u64::from_le_bytes(kepala[32..40].try_into().unwrap());
    let phentsize = u16::from_le_bytes(kepala[54..56].try_into().unwrap()) as usize;
    let phnum = u16::from_le_bytes(kepala[56..58].try_into().unwrap());
    // Satu entri program header ELF64 butuh setidaknya sampai p_filesz.
    if phoff == 0 || phnum == 0 || phentsize < 40 {
        return None;
    }
    let mut phdr = vec![0u8; phentsize];
    for i in 0..phnum as u64 {
        let posisi = phoff.checked_add(i.checked_mul(phentsize as u64)?)?;
        f.seek(SeekFrom::Start(posisi)).ok()?;
        let mut terisi = 0;
        while terisi < phentsize {
            match f.read(&mut phdr[terisi..]) {
                Ok(0) => return None,
                Ok(k) => terisi += k,
                Err(_) => return None,
            }
        }
        let tipe = u32::from_le_bytes(phdr[0..4].try_into().unwrap());
        if tipe != 3 {
            continue; // bukan PT_INTERP
        }
        let p_offset = u64::from_le_bytes(phdr[8..16].try_into().unwrap());
        let p_filesz = u64::from_le_bytes(phdr[32..40].try_into().unwrap());
        // Bounds-checked: hanya baca dalam berkas, maks 4096 byte.
        let mau = p_filesz.min(MAKS_INTERP);
        f.seek(SeekFrom::Start(p_offset)).ok()?;
        let mut mentah = Vec::new();
        let mut sisa = mau;
        let mut tmp = [0u8; 512];
        while sisa > 0 {
            let ambil = (sisa.min(tmp.len() as u64)) as usize;
            match f.read(&mut tmp[..ambil]) {
                Ok(0) => break,
                Ok(k) => {
                    mentah.extend_from_slice(&tmp[..k]);
                    sisa -= k as u64;
                }
                Err(_) => break,
            }
        }
        let akhir = mentah.iter().position(|&b| b == 0).unwrap_or(mentah.len());
        return Some(String::from_utf8_lossy(&mentah[..akhir]).into_owned());
    }
    None
}

/// `true` bila nama berkas cocok dengan pola `ld-linux*.so*`.
fn nama_loader(nama: &str) -> bool {
    nama.starts_with("ld-linux") && nama.contains(".so")
}

/// `true` bila direktori `dir` langsung berisi loader bundled.
fn ada_loader_di(dir: &Path) -> bool {
    let Ok(isi) = std::fs::read_dir(dir) else {
        return false;
    };
    isi.filter_map(|e| e.ok())
        .any(|e| nama_loader(&e.file_name().to_string_lossy()) && e.path().is_file())
}

/// `true` bila payload membawa loader `ld-linux*.so*` di tempat lazim:
/// langsung di bawah {lib64, lib, usr/lib, usr/lib64}, atau satu tingkat
/// lebih dalam di bawah usr/lib (mis. usr/lib/x86_64-linux-gnu/).
/// Hanya menurun ke subdirektori asli, bukan symlink, jadi tak ada loop.
fn ada_loader_bundled(payload: &Path) -> bool {
    for sub in ["lib64", "lib", "usr/lib", "usr/lib64"] {
        if ada_loader_di(&payload.join(sub)) {
            return true;
        }
    }
    let usr_lib = payload.join("usr/lib");
    if let Ok(isi) = std::fs::read_dir(&usr_lib) {
        for entri in isi.filter_map(|e| e.ok()) {
            // file_type() pada DirEntry tidak mengikuti symlink.
            let direktori_asli = entri.file_type().map(|t| t.is_dir()).unwrap_or(false);
            if direktori_asli && ada_loader_di(&entri.path()) {
                return true;
            }
        }
    }
    false
}

/// Klasifikasikan sebuah interp ELF: musl -> direct, loader yang dibawa
/// payload (di jalur interp itu sendiri atau di direktori lazim) -> bundled,
/// sisanya loader glibc host -> namespace.
fn klasifikasi_interp(payload: &Path, interp: Option<String>) -> (Option<String>, Mode) {
    let Some(s) = interp else {
        return (None, Mode::Direct);
    };
    if s.contains("ld-musl") {
        return (Some(s), Mode::Direct);
    }
    // Jalur interp relatif terhadap payload harus tetap di dalam payload.
    let relatif = s.trim_start_matches('/');
    let di_dalam = !Path::new(relatif)
        .components()
        .any(|c| matches!(c, Component::ParentDir));
    let terikat = (di_dalam && payload.join(relatif).is_file()) || ada_loader_bundled(payload);
    let mode = if terikat {
        Mode::Bundled
    } else {
        Mode::Namespace
    };
    (Some(s), mode)
}

/// Klasifikasikan berkas ELF64 di `jalur` terhadap payload-nya.
/// None bila berkasnya bukan ELF64 little-endian.
fn klasifikasi_elf(payload: &Path, jalur: &Path) -> Option<(Option<String>, Mode)> {
    let mut f = File::open(jalur).ok()?;
    let mut awal = [0u8; 6];
    let mut terisi = 0;
    while terisi < awal.len() {
        match f.read(&mut awal[terisi..]) {
            Ok(0) => return None,
            Ok(k) => terisi += k,
            Err(_) => return None,
        }
    }
    if !elf64_awal(&awal) {
        return None;
    }
    Some(klasifikasi_interp(payload, baca_interp(&mut f)))
}

/// Selesaikan jalur entry relatif di dalam payload. Jalur absolut dan
/// komponen `..` ditolak; hasilnya tidak pernah keluar dari payload.
fn selesaikan_entry(payload: &Path, rel: &str) -> Result<PathBuf, String> {
    let jalur = Path::new(rel);
    let ditolak = rel.is_empty()
        || jalur.is_absolute()
        || jalur.components().any(|c| {
            matches!(
                c,
                Component::ParentDir | Component::RootDir | Component::Prefix(_)
            )
        });
    if ditolak {
        return Err(format!("jalur entry tidak valid: {rel}"));
    }
    Ok(payload.join(jalur))
}

/// Kandidat berkas di dalam payload untuk satu kata dari teks skrip.
/// Kata absolut dipetakan relatif terhadap payload; kata dengan `..`
/// ditolak. Kandidat kedua: sufiks kata mulai dari direktori atas yang dikenal
/// (usr/, bin/, lib/, lib64/, opt/) — AppRun umum memakai idiom
/// `$(dirname "$0")/usr/bin/app` yang mengotori kata untuhnya.
fn kandidat_skrip(payload: &Path, kata: &str) -> Vec<PathBuf> {
    let bersih = kata.trim_matches(|c| c == '\'' || c == '"' || c == '`');
    if bersih.is_empty() {
        return Vec::new();
    }
    let mut out = Vec::new();
    let mut dorong = |rel: &str| {
        let rel = rel.trim_start_matches('/');
        if rel.is_empty() {
            return;
        }
        let jalur = Path::new(rel);
        if jalur
            .components()
            .any(|c| matches!(c, Component::ParentDir))
        {
            return;
        }
        let p = payload.join(rel);
        if !out.contains(&p) {
            out.push(p);
        }
    };
    dorong(bersih);
    for atas in ["usr/", "bin/", "lib/", "lib64/", "opt/"] {
        let mut mulai = 0;
        while let Some(i) = bersih[mulai..].find(atas) {
            let i = mulai + i;
            let suf = bersih[i..].trim_end_matches(|c| c == '\'' || c == '"' || c == '`');
            dorong(suf);
            mulai = i + atas.len();
        }
    }
    out
}

/// Baca teks skrip (maks 1 MiB pertama) untuk dipindai kata per kata.
fn baca_teks(jalur: &Path) -> String {
    let Ok(mut f) = File::open(jalur) else {
        return String::new();
    };
    let mut mentah = Vec::new();
    let _ = f.by_ref().take(MAKS_SKRIP).read_to_end(&mut mentah);
    String::from_utf8_lossy(&mentah).into_owned()
}

/// Periksa entry payload: ELF64 dibaca langsung, skrip dipindai kata per
/// kata mencari berkas ELF pertama di dalam payload sebagai sasarannya.
fn probe(payload: &Path, rel_entry: &str) -> Result<HasilProbe, String> {
    let entry = selesaikan_entry(payload, rel_entry)?;
    if !entry.is_file() {
        return Err(format!("berkas entry tidak ditemukan: {}", entry.display()));
    }
    if elf64_awal(&baca_awal(&entry, 6)) {
        let (interp, mode) = klasifikasi_elf(payload, &entry).unwrap_or((None, Mode::Unknown));
        return Ok(HasilProbe {
            elf: true,
            interp,
            mode,
        });
    }
    // Entry skrip: loader bundled yang dibawa payload didahulukan.
    if ada_loader_bundled(payload) {
        return Ok(HasilProbe {
            elf: false,
            interp: None,
            mode: Mode::Bundled,
        });
    }
    for kata in baca_teks(&entry).split_whitespace() {
        for kandidat in kandidat_skrip(payload, kata) {
            if !kandidat.is_file() {
                continue;
            }
            let awal = baca_awal(&kandidat, 4);
            if awal.len() < 4 || &awal[..4] != MAGIC_ELF {
                continue;
            }
            // Kandidat pertama yang ber-magic ELF menentukan klasifikasi.
            let (interp, mode) = klasifikasi_elf(payload, &kandidat).unwrap_or((None, Mode::Unknown));
            return Ok(HasilProbe {
                elf: false,
                interp,
                mode,
            });
        }
    }
    Ok(HasilProbe {
        elf: false,
        interp: None,
        mode: Mode::Unknown,
    })
}

/// Hasil pindai verneed: versi maksimum yang ditemukan di berkas.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
struct HasilVerneed {
    /// (mayor, minor) dari `GLIBC_<mayor>.<minor>`; komponen ketiga
    /// opsional (mis. `GLIBC_2.34.1`) diabaikan.
    glibc: Option<(u32, u32)>,
    /// (mayor, minor, patch) dari `GLIBCXX_<mayor>.<minor>.<patch>`.
    glibcxx: Option<(u32, u32, u32)>,
}

/// Baca satu komponen angka desimal di data[*pos..], memajukan `pos`
/// melewatinya. None bila tak ada digit di situ.
fn baca_angka(data: &[u8], pos: &mut usize) -> Option<u32> {
    let mut nilai: u64 = 0;
    let mut ada = false;
    while *pos < data.len() && data[*pos].is_ascii_digit() {
        nilai = nilai
            .saturating_mul(10)
            .saturating_add(u64::from(data[*pos] - b'0'));
        *pos += 1;
        ada = true;
    }
    ada.then(|| u32::try_from(nilai).unwrap_or(u32::MAX))
}

/// Cari versi tertinggi di `data` setelah setiap kemunculan `prefiks`:
/// `wajib` komponen angka yang dipisah titik (mis. 2 untuk `GLIBC_2.34`,
/// 3 untuk `GLIBCXX_3.4.29`). Perbandingan numerik per komponen, jadi
/// 2.34 > 2.4. Byte sesudah komponen terakhir tidak diperiksa, sehingga
/// komponen opsional ketiga pada `GLIBC_` ikut diterima. None bila tak
/// ada kemunculan yang utuh.
fn versi_tertinggi(data: &[u8], prefiks: &[u8], wajib: usize) -> Option<Vec<u32>> {
    if data.len() < prefiks.len() {
        return None;
    }
    let mut terbaik: Option<Vec<u32>> = None;
    for mulai in 0..=data.len() - prefiks.len() {
        if &data[mulai..mulai + prefiks.len()] != prefiks {
            continue;
        }
        let mut pos = mulai + prefiks.len();
        let mut komponen: Vec<u32> = Vec::with_capacity(wajib);
        let mut valid = true;
        for k in 0..wajib {
            if k > 0 {
                if pos < data.len() && data[pos] == b'.' {
                    pos += 1;
                } else {
                    valid = false;
                    break;
                }
            }
            match baca_angka(data, &mut pos) {
                Some(n) => komponen.push(n),
                None => {
                    valid = false;
                    break;
                }
            }
        }
        if valid
            && terbaik
                .as_ref()
                .map_or(true, |t| komponen.as_slice() > t.as_slice())
        {
            terbaik = Some(komponen);
        }
    }
    terbaik
}

/// Pindai `data` mencari string versi `GLIBC_x.y` dan `GLIBCXX_x.y.z`.
/// Err bila `data` bukan ELF (magic salah atau terlalu pendek).
fn pindai_verneed(data: &[u8]) -> Result<HasilVerneed, ()> {
    if data.len() < 4 || &data[..4] != MAGIC_ELF {
        return Err(());
    }
    let glibc = versi_tertinggi(data, b"GLIBC_", 2).map(|v| (v[0], v[1]));
    let glibcxx = versi_tertinggi(data, b"GLIBCXX_", 3).map(|v| (v[0], v[1], v[2]));
    Ok(HasilVerneed { glibc, glibcxx })
}

/// Baca sampai BATAS_PINDAI byte pertama berkas di `jalur`.
fn baca_terbatas(jalur: &Path) -> std::io::Result<Vec<u8>> {
    let mut data = Vec::new();
    File::open(jalur)?
        .take(BATAS_PINDAI)
        .read_to_end(&mut data)?;
    Ok(data)
}

fn main() -> ExitCode {
    let arg: Vec<String> = std::env::args().collect();
    match arg.get(1).map(String::as_str) {
        Some("offset") if arg.len() == 3 => match File::open(&arg[2]) {
            Ok(f) => {
                let ukuran = f.metadata().map(|m| m.len()).unwrap_or(u64::MAX);
                match cari_offset(f, ukuran) {
                    Some(o) => {
                        println!("offset={o}");
                        ExitCode::SUCCESS
                    }
                    None => {
                        eprintln!("senja-elfprobe: squashfs tidak ditemukan");
                        ExitCode::from(1)
                    }
                }
            }
            Err(e) => {
                eprintln!("senja-elfprobe: tidak dapat membuka {}: {e}", arg[2]);
                ExitCode::from(2)
            }
        },
        Some("verneed") if arg.len() == 3 => match baca_terbatas(Path::new(&arg[2])) {
            Ok(data) => match pindai_verneed(&data) {
                Ok(h) => {
                    match h.glibc {
                        Some((mayor, minor)) => println!("maxglibc={mayor}.{minor}"),
                        None => println!("maxglibc=none"),
                    }
                    match h.glibcxx {
                        Some((mayor, minor, patch)) => {
                            println!("maxglibcxx={mayor}.{minor}.{patch}")
                        }
                        None => println!("maxglibcxx=none"),
                    }
                    ExitCode::SUCCESS
                }
                Err(()) => {
                    eprintln!("senja-elfprobe: bukan ELF");
                    ExitCode::from(1)
                }
            },
            Err(e) => {
                eprintln!("senja-elfprobe: tidak dapat membaca {}: {e}", arg[2]);
                ExitCode::from(2)
            }
        },
        Some("probe") if arg.len() == 3 || arg.len() == 4 => {
            let entry = arg.get(3).map(String::as_str).unwrap_or("AppRun");
            match probe(Path::new(&arg[2]), entry) {
                Ok(h) => {
                    println!("kind={}", if h.elf { "elf" } else { "script" });
                    match &h.interp {
                        Some(s) => println!("interp={s}"),
                        None => println!("interp=none"),
                    }
                    println!("mode={}", h.mode.sebagai_str());
                    ExitCode::SUCCESS
                }
                Err(pesan) => {
                    eprintln!("senja-elfprobe: {pesan}");
                    ExitCode::from(2)
                }
            }
        }
        _ => {
            eprintln!("pemakaian: senja-elfprobe offset BERKAS");
            eprintln!("           senja-elfprobe probe DIREKTORI_PAYLOAD [ENTRY]");
            eprintln!("           senja-elfprobe verneed BERKAS");
            ExitCode::from(2)
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::io::Cursor;
    use std::sync::atomic::{AtomicUsize, Ordering};

    static PENGHITUNG: AtomicUsize = AtomicUsize::new(0);

    /// Direktori temp unik per uji; dibersihkan saat drop.
    struct TempDir(PathBuf);

    impl TempDir {
        fn baru(tag: &str) -> TempDir {
            let n = PENGHITUNG.fetch_add(1, Ordering::SeqCst);
            let p = std::env::temp_dir().join(format!(
                "senja-elfprobe-uji-{tag}-{}-{n}",
                std::process::id()
            ));
            let _ = std::fs::remove_dir_all(&p);
            std::fs::create_dir_all(&p).unwrap();
            TempDir(p)
        }
        fn jalur(&self) -> &Path {
            &self.0
        }
    }

    impl Drop for TempDir {
        fn drop(&mut self) {
            let _ = std::fs::remove_dir_all(&self.0);
        }
    }

    /// Tulis superblock squashfs minimal yang valid di buf[offset..].
    fn tulis_superblock(buf: &mut [u8], offset: usize, versi: u32) {
        // tata letak squashfs_fs.h sungguhan: block_size @12, compression u16
        // @20, block_log u16 @22, s_major u16 @28, s_minor u16 @30, bytes_used @40
        buf[offset..offset + 4].copy_from_slice(b"hsqs");
        buf[offset + 12..offset + 16].copy_from_slice(&131072u32.to_le_bytes());
        buf[offset + 20..offset + 22].copy_from_slice(&1u16.to_le_bytes());
        buf[offset + 22..offset + 24].copy_from_slice(&17u16.to_le_bytes());
        buf[offset + 28..offset + 30].copy_from_slice(&(versi as u16).to_le_bytes());
        buf[offset + 40..offset + 48].copy_from_slice(&100u64.to_le_bytes());
    }

    #[test]
    fn offset_valid_di_4096() {
        let mut data = vec![0u8; 8192];
        tulis_superblock(&mut data, 4096, 4);
        assert_eq!(
            cari_offset(Cursor::new(&data), data.len() as u64),
            Some(4096)
        );
    }

    #[test]
    fn offset_versi_salah_ditolak() {
        let mut data = vec![0u8; 8192];
        tulis_superblock(&mut data, 4096, 3);
        assert_eq!(cari_offset(Cursor::new(&data), data.len() as u64), None);
        // Kandidat valid sesudahnya tetap ditemukan.
        tulis_superblock(&mut data, 6000, 4);
        assert_eq!(
            cari_offset(Cursor::new(&data), data.len() as u64),
            Some(6000)
        );
    }

    #[test]
    fn offset_tanpa_magic() {
        let data = vec![0u8; 8192];
        assert_eq!(cari_offset(Cursor::new(&data), data.len() as u64), None);
        // bytes_used melebihi ukuran berkas juga ditolak.
        let mut data = vec![0u8; 8192];
        tulis_superblock(&mut data, 4096, 4);
        data[4096 + 40..4096 + 48].copy_from_slice(&999_999u64.to_le_bytes());
        assert_eq!(cari_offset(Cursor::new(&data), data.len() as u64), None);
    }

    #[test]
    fn offset_melintasi_batas_potongan() {
        // Kepala superblock dimulai sebelum batas 64 KiB dan berakhir sesudahnya.
        let mut data = vec![0u8; 256 * 1024];
        tulis_superblock(&mut data, 64 * 1024 - 16, 4);
        assert_eq!(
            cari_offset(Cursor::new(&data), data.len() as u64),
            Some(64 * 1024 - 16)
        );
    }

    /// Bangun ELF64 minimal: header 64 byte + satu program header.
    /// Bila interp Some, program headernya PT_INTERP ke string itu.
    fn tulis_elf(jalur: &Path, interp: Option<&str>) {
        let mut data = vec![0u8; 64];
        data[0..4].copy_from_slice(b"\x7fELF");
        data[4] = 2; // ELFCLASS64
        data[5] = 1; // little-endian
        data[32..40].copy_from_slice(&64u64.to_le_bytes()); // e_phoff
        data[52..54].copy_from_slice(&64u16.to_le_bytes()); // e_ehsize
        data[54..56].copy_from_slice(&56u16.to_le_bytes()); // e_phentsize
        data[56..58].copy_from_slice(&1u16.to_le_bytes()); // e_phnum
        let mut phdr = vec![0u8; 56];
        if let Some(s) = interp {
            phdr[0..4].copy_from_slice(&3u32.to_le_bytes()); // PT_INTERP
            phdr[8..16].copy_from_slice(&120u64.to_le_bytes()); // p_offset
            phdr[32..40].copy_from_slice(&((s.len() + 1) as u64).to_le_bytes());
            data.extend_from_slice(&phdr);
            data.extend_from_slice(s.as_bytes());
            data.push(0);
        } else {
            // PT_NULL: tidak ada PT_INTERP.
            data.extend_from_slice(&phdr);
        }
        if let Some(induk) = jalur.parent() {
            std::fs::create_dir_all(induk).unwrap();
        }
        std::fs::write(jalur, data).unwrap();
    }

    #[test]
    fn elf_tanpa_interp_direct() {
        let tmp = TempDir::baru("tanpa-interp");
        let payload = tmp.jalur().join("payload");
        tulis_elf(&payload.join("AppRun"), None);
        let h = probe(&payload, "AppRun").unwrap();
        assert!(h.elf);
        assert_eq!(h.interp, None);
        assert_eq!(h.mode, Mode::Direct);
    }

    #[test]
    fn elf_musl_direct() {
        let tmp = TempDir::baru("musl");
        let payload = tmp.jalur().join("payload");
        tulis_elf(&payload.join("AppRun"), Some("/lib/ld-musl-x86_64.so.1"));
        let h = probe(&payload, "AppRun").unwrap();
        assert!(h.elf);
        assert_eq!(h.interp.as_deref(), Some("/lib/ld-musl-x86_64.so.1"));
        assert_eq!(h.mode, Mode::Direct);
    }

    #[test]
    fn elf_glibc_tanpa_loader_namespace() {
        let tmp = TempDir::baru("glibc-tanpa");
        let payload = tmp.jalur().join("payload");
        tulis_elf(&payload.join("AppRun"), Some("/lib64/ld-linux-x86-64.so.2"));
        let h = probe(&payload, "AppRun").unwrap();
        assert!(h.elf);
        assert_eq!(h.interp.as_deref(), Some("/lib64/ld-linux-x86-64.so.2"));
        assert_eq!(h.mode, Mode::Namespace);
    }

    #[test]
    fn elf_glibc_dengan_loader_bundled() {
        let tmp = TempDir::baru("glibc-dengan");
        let payload = tmp.jalur().join("payload");
        tulis_elf(&payload.join("AppRun"), Some("/lib64/ld-linux-x86-64.so.2"));
        // Loader di jalur interp sendiri.
        let loader = payload.join("lib64/ld-linux-x86-64.so.2");
        std::fs::create_dir_all(loader.parent().unwrap()).unwrap();
        std::fs::write(&loader, []).unwrap();
        let h = probe(&payload, "AppRun").unwrap();
        assert_eq!(h.mode, Mode::Bundled);
    }

    #[test]
    fn elf_glibc_loader_di_usr_lib_dalam_bundled() {
        let tmp = TempDir::baru("glibc-dalam");
        let payload = tmp.jalur().join("payload");
        tulis_elf(&payload.join("AppRun"), Some("/lib64/ld-linux-x86-64.so.2"));
        // Loader satu tingkat di bawah usr/lib, di luar jalur interp.
        let loader = payload.join("usr/lib/x86_64-linux-gnu/ld-linux-x86-64.so.2");
        std::fs::create_dir_all(loader.parent().unwrap()).unwrap();
        std::fs::write(&loader, []).unwrap();
        let h = probe(&payload, "AppRun").unwrap();
        assert_eq!(h.mode, Mode::Bundled);
    }

    #[test]
    fn skrip_mengikuti_elf_sasarannya() {
        let tmp = TempDir::baru("skrip-elf");
        let payload = tmp.jalur().join("payload");
        tulis_elf(
            &payload.join("usr/bin/app"),
            Some("/lib/ld-musl-x86_64.so.1"),
        );
        std::fs::create_dir_all(&payload).unwrap();
        std::fs::write(
            payload.join("AppRun"),
            "#!/bin/sh\nexec ./usr/bin/app \"$@\"\n",
        )
        .unwrap();
        let h = probe(&payload, "AppRun").unwrap();
        assert!(!h.elf);
        assert_eq!(h.interp.as_deref(), Some("/lib/ld-musl-x86_64.so.1"));
        assert_eq!(h.mode, Mode::Direct);
    }

    #[test]
    fn skrip_tanpa_sasaran_unknown() {
        let tmp = TempDir::baru("skrip-hilang");
        let payload = tmp.jalur().join("payload");
        std::fs::create_dir_all(&payload).unwrap();
        std::fs::write(
            payload.join("AppRun"),
            "#!/bin/sh\nexec ./usr/bin/hilang \"$@\"\n",
        )
        .unwrap();
        let h = probe(&payload, "AppRun").unwrap();
        assert!(!h.elf);
        assert_eq!(h.interp, None);
        assert_eq!(h.mode, Mode::Unknown);
    }

    #[test]
    fn entry_jahat_ditolak() {
        let tmp = TempDir::baru("entry-jahat");
        let payload = tmp.jalur().join("payload");
        std::fs::create_dir_all(&payload).unwrap();
        assert!(probe(&payload, "../keluar").is_err());
        assert!(probe(&payload, "/etc/passwd").is_err());
        assert!(probe(&payload, "a/../../keluar").is_err());
        assert!(probe(&payload, "tidak-ada").is_err());
    }

    #[test]
    fn verneed_glibc_maksimum_numerik() {
        let mut data = b"\x7fELF".to_vec();
        data.extend_from_slice(b"GLIBC_2.17\0GLIBC_2.34.9\0GLIBC_2.4\0");
        let h = pindai_verneed(&data).unwrap();
        assert_eq!(h.glibc, Some((2, 34)));
        assert_eq!(h.glibcxx, None);
    }

    #[test]
    fn verneed_glibcxx_maksimum_numerik() {
        let mut data = b"\x7fELF".to_vec();
        data.extend_from_slice(b"GLIBCXX_3.4.29\0GLIBCXX_3.4.9\0");
        let h = pindai_verneed(&data).unwrap();
        assert_eq!(h.glibc, None);
        assert_eq!(h.glibcxx, Some((3, 4, 29)));
    }

    #[test]
    fn verneed_tanpa_pola_none() {
        // Potongan tak utuh (GLIBC_2. , GLIBC_x.y, GLIBCXX_3.4) tak dihitung.
        let data = b"\x7fELF GLIBC_2. GLIBC_x.y GLIBCXX_3.4";
        let h = pindai_verneed(data).unwrap();
        assert_eq!(
            h,
            HasilVerneed {
                glibc: None,
                glibcxx: None
            }
        );
    }

    #[test]
    fn verneed_bukan_elf_ditolak() {
        assert!(pindai_verneed(b"bukan GLIBC_2.34").is_err());
        assert!(pindai_verneed(b"").is_err());
        assert!(pindai_verneed(b"\x7fEL").is_err());
    }
}
