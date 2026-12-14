//! senja-efiboot - atur menu boot UEFI (variabel Boot####, BootOrder, BootNext).
//!
//!   senja-efiboot list                          daftar entri boot
//!   senja-efiboot add DISK PART PATH LABEL [--first]
//!                                               tambah/perbarui entri, mis.
//!                                               add /dev/nvme0n1 1 '\EFI\senja\senja.efi' 'Senja Linux'
//!   senja-efiboot find windows|LABEL            nomor entri (Windows Boot Manager / label)
//!   senja-efiboot next NUM|windows|LABEL        boot berikutnya saja ke entri itu (BootNext)
//!   senja-efiboot first NUM                     jadikan entri pertama di BootOrder
//!   senja-efiboot delete NUM                    hapus entri
//!
//! Bekerja lewat efivarfs (/sys/firmware/efi/efivars; untuk uji: $SENJA_EFIVARS).
//! Hanya PC yang menyala dalam mode UEFI.
mod opt;

use opt::Entry;
use std::fs::{self, File, OpenOptions};
use std::io::{self, Write};
use std::os::fd::AsRawFd;
use std::os::unix::fs::{FileExt, OpenOptionsExt};
use std::process::ExitCode;

const GUID: &str = "8be4df61-93ca-11d2-aa0d-00e098032b8c";
const ATTR: u32 = 7; // NON_VOLATILE | BOOTSERVICE | RUNTIME
const FS_IOC_GETFLAGS: libc::c_ulong = 0x8008_6601;
const FS_IOC_SETFLAGS: libc::c_ulong = 0x4008_6602;
const FS_IMMUTABLE_FL: libc::c_int = 0x10;
const BLKSSZGET: libc::c_ulong = 0x1268;

struct Fail(String);
impl From<io::Error> for Fail {
    fn from(e: io::Error) -> Self {
        Fail(e.to_string())
    }
}
type R<T> = Result<T, Fail>;
fn fail<T>(m: impl Into<String>) -> R<T> {
    Err(Fail(m.into()))
}

fn vars() -> String {
    std::env::var("SENJA_EFIVARS").unwrap_or_else(|_| "/sys/firmware/efi/efivars".into())
}
fn var_path(name: &str) -> String {
    format!("{}/{name}-{GUID}", vars())
}

// --- efivarfs ---------------------------------------------------------------
fn var_read(name: &str) -> Option<Vec<u8>> {
    let d = fs::read(var_path(name)).ok()?;
    (d.len() >= 4).then(|| d[4..].to_vec()) // 4 byte pertama: atribut
}

/// efivarfs menandai variabel immutable
fn mutable(p: &str) {
    let Ok(f) = File::open(p) else { return };
    let mut fl: libc::c_int = 0;
    unsafe {
        if libc::ioctl(f.as_raw_fd(), FS_IOC_GETFLAGS as _, &mut fl) == 0 && fl & FS_IMMUTABLE_FL != 0 {
            fl &= !FS_IMMUTABLE_FL;
            libc::ioctl(f.as_raw_fd(), FS_IOC_SETFLAGS as _, &fl);
        }
    }
}

fn var_write(name: &str, d: &[u8]) -> R<()> {
    let p = var_path(name);
    mutable(&p);
    if std::env::var_os("SENJA_EFIVARS").is_some() {
        let _ = fs::remove_file(&p); // uji pada berkas biasa: efivarfs mengganti isi utuh, berkas biasa tidak
    }
    let mut b = ATTR.to_le_bytes().to_vec();
    b.extend_from_slice(d);
    // efivarfs butuh satu write() untuk atribut + isi
    let r = OpenOptions::new().write(true).create(true).mode(0o644).open(&p).and_then(|mut f| {
        let n = f.write(&b)?;
        if n == b.len() { Ok(()) } else { Err(io::Error::other("tulis tidak lengkap")) }
    });
    r.map_err(|e| Fail(format!("menulis {name}: {e}")))
}

fn var_delete(name: &str) -> R<()> {
    let p = var_path(name);
    mutable(&p);
    match fs::remove_file(&p) {
        Err(e) if e.kind() != io::ErrorKind::NotFound => fail("gagal menghapus variabel"),
        _ => Ok(()),
    }
}

fn load() -> R<Vec<Entry>> {
    let dir = fs::read_dir(vars()).or_else(|_| fail("efivarfs tidak tersedia (PC tidak menyala dalam mode UEFI?)"))?;
    let mut v: Vec<Entry> = dir
        .flatten()
        .filter_map(|de| opt::boot_var_num(de.file_name().to_str()?, GUID))
        .filter_map(|n| opt::parse(n, &var_read(&format!("Boot{n:04X}"))?))
        .collect();
    v.sort_by_key(|e| e.num);
    Ok(v)
}

fn order() -> Vec<u16> {
    var_read("BootOrder").map(|d| opt::order_from(&d)).unwrap_or_default()
}

fn sector_size(f: &File) -> u64 {
    let mut ss: libc::c_int = 512;
    if unsafe { libc::ioctl(f.as_raw_fd(), BLKSSZGET as _, &mut ss) } != 0 || !(512..=4096).contains(&ss) {
        ss = 512;
    }
    ss as u64
}

/// masih adakah partisi GPT dengan GUID ini di salah satu disk? (entri lama milik Windows
/// yang disknya sudah dihapus/dicabut tidak dianggap)
fn part_exists(want: &[u8; 16]) -> bool {
    let Ok(dir) = fs::read_dir("/sys/block") else { return true };
    let skip = |n: &str| n.starts_with('.') || ["loop", "ram", "zram", "sr"].iter().any(|p| n.starts_with(p));
    dir.flatten().filter_map(|de| de.file_name().into_string().ok()).filter(|n| !skip(n)).any(|n| {
        let Ok(f) = File::open(format!("/dev/{n}")) else { return false };
        let ss = sector_size(&f);
        let mut h = vec![0u8; ss as usize];
        if f.read_exact_at(&mut h, ss).is_err() || &h[..8] != b"EFI PART" {
            return false;
        }
        let lba = u64::from_le_bytes(h[72..80].try_into().unwrap());
        let cnt = u32::from_le_bytes(h[80..84].try_into().unwrap()) as usize;
        let esz = u32::from_le_bytes(h[84..88].try_into().unwrap()) as usize;
        if cnt > 1024 || !(128..=1024).contains(&esz) {
            return false;
        }
        let mut t = vec![0u8; cnt * esz];
        f.read_exact_at(&mut t, lba * ss).is_ok() && t.chunks_exact(esz).any(|e| e[16..32] == want[..])
    })
}

fn find(what: &str) -> R<Option<u16>> {
    Ok(load()?
        .iter()
        .find(|e| {
            if what.eq_ignore_ascii_case("windows") {
                opt::is_windows(e) && e.guid.as_ref().is_none_or(part_exists)
            } else {
                e.label.eq_ignore_ascii_case(what)
            }
        })
        .map(|e| e.num))
}

fn to_num(s: &str) -> R<u16> {
    if let Ok(v) = u16::from_str_radix(s, 16) {
        return Ok(v);
    }
    find(s)?.map_or_else(|| fail(format!("entri '{s}' tidak ditemukan")), Ok)
}

/// GPT: data partisi untuk node HD(): (awal, ukuran dalam sektor, GUID unik)
fn gpt_part(disk: &str, pn: u32) -> R<(u64, u64, [u8; 16])> {
    let f = File::open(disk).or_else(|_| fail("tidak bisa membuka disk"))?;
    let ss = sector_size(&f);
    let mut h = [0u8; 512];
    if f.read_exact_at(&mut h, ss).is_err() || &h[..8] != b"EFI PART" {
        return fail("disk tidak memakai GPT");
    }
    let elba = u64::from_le_bytes(h[72..80].try_into().unwrap());
    let esz = u32::from_le_bytes(h[84..88].try_into().unwrap()) as u64;
    let mut e = [0u8; 128];
    if esz < 128 || pn == 0 || f.read_exact_at(&mut e, elba * ss + (pn as u64 - 1) * esz).is_err() {
        return fail("tabel GPT tidak terbaca");
    }
    if e[..16] == [0; 16] {
        return fail("partisi tidak ada");
    }
    let (s, l) = (u64::from_le_bytes(e[32..40].try_into().unwrap()), u64::from_le_bytes(e[40..48].try_into().unwrap()));
    Ok((s, l - s + 1, e[16..32].try_into().unwrap()))
}

fn cmd_add(disk: &str, pn: u32, path: &str, label: &str, first: bool) -> R<()> {
    let (st, sz, g) = gpt_part(disk, pn)?;
    let b = opt::encode(label, pn, st, sz, &g, path);
    if b.is_empty() {
        return fail("path boot terlalu panjang (melebihi batas load option UEFI)");
    }
    let ents = load()?;
    // pasang ulang: perbarui entri yang sama
    let num = match ents.iter().find(|e| e.label.eq_ignore_ascii_case(label)) {
        Some(e) => e.num,
        None => opt::free_num(&ents.iter().map(|e| e.num).collect::<Vec<_>>()).map_or_else(|| fail("menu boot penuh"), Ok)?,
    };
    var_write(&format!("Boot{num:04X}"), &b)?;
    var_write("BootOrder", &opt::order_bytes(&opt::order_with(&order(), num, first)))?;
    println!("{num:04X}");
    Ok(())
}

fn cmd_list() -> R<()> {
    let ents = load()?;
    let cur = var_read("BootCurrent").and_then(|d| opt::order_from(&d).first().copied());
    let o: Vec<String> = order().iter().map(|v| format!(" {v:04X}")).collect();
    println!("BootOrder:{}", o.concat());
    for e in ents {
        println!(
            "{:04X}{} {} {:<28} {} {}",
            e.num,
            if cur == Some(e.num) { "<" } else { " " },
            if e.active { '*' } else { ' ' },
            e.label,
            e.part,
            e.path
        );
    }
    Ok(())
}

fn run(a: &[&str]) -> R<u8> {
    match a {
        ["list", ..] => cmd_list()?,
        ["add", disk, pn, path, label, rest @ ..] => cmd_add(disk, pn.parse().unwrap_or(0), path, label, rest.first() == Some(&"--first"))?,
        ["find", what] => match find(what)? {
            Some(n) => println!("{n:04X}"),
            None => return Ok(1),
        },
        ["next", what] => var_write("BootNext", &to_num(what)?.to_le_bytes())?,
        ["first", what] => {
            let n = to_num(what)?;
            var_write("BootOrder", &opt::order_bytes(&opt::order_with(&order(), n, true)))?
        }
        ["delete", what] => {
            let n = to_num(what)?;
            var_write("BootOrder", &opt::order_bytes(&opt::order_without(&order(), n)))?;
            var_delete(&format!("Boot{n:04X}"))?
        }
        _ => {
            eprintln!(
                "pakai: senja-efiboot list | add DISK PART PATH LABEL [--first] | find windows|LABEL\n                     | next NUM|windows|LABEL | first NUM | delete NUM"
            );
            return Ok(2);
        }
    }
    Ok(0)
}

fn main() -> ExitCode {
    let args: Vec<String> = std::env::args().skip(1).collect();
    let a: Vec<&str> = args.iter().map(String::as_str).collect();
    match run(&a) {
        Ok(c) => ExitCode::from(c),
        Err(Fail(m)) => {
            eprintln!("senja-efiboot: {m}");
            ExitCode::FAILURE
        }
    }
}
