//! Format GPT (UEFI spec bab 5): logika murni tanpa I/O, supaya bisa diuji.

pub const EFI_SYSTEM: &str = "C12A7328-F81F-11D2-BA4B-00A0C93EC93B";
pub const LINUX_DATA: &str = "0FC63DAF-8483-4772-8E79-3D69D8477DE4";
const KNOWN: [(&str, &str); 6] = [
    (EFI_SYSTEM, "efi"),
    ("E3C9E316-0B5C-4DB8-817D-F92DF00215AE", "msr"),
    ("EBD0A0A2-B9E5-4433-87C0-68B6B72699C7", "basicdata"),
    ("DE94BBA4-06D1-4D40-A16A-BFD50179D6AC", "winrecovery"),
    (LINUX_DATA, "linux"),
    ("0657FD6D-A4AB-43C4-84E5-0933C84B4F4F", "swap"),
];

pub fn crc32(data: &[u8]) -> u32 {
    let mut c = 0xFFFF_FFFFu32;
    for &b in data {
        c ^= b as u32;
        for _ in 0..8 {
            c = (c >> 1) ^ (0xEDB8_8320 & (c & 1).wrapping_neg());
        }
    }
    !c
}

/// GUID teks "AABBCCDD-EEFF-GGHH-IIJJ-KKLLMMNNOOPP" -> 16 byte (3 bagian pertama little-endian)
pub fn guid(s: &str) -> [u8; 16] {
    const ORD: [usize; 16] = [3, 2, 1, 0, 5, 4, 7, 6, 8, 9, 10, 11, 12, 13, 14, 15];
    let hex: Vec<u8> = s.bytes().filter(|&c| c != b'-').collect();
    assert_eq!(hex.len(), 32, "GUID tidak valid: {s}");
    let mut raw = [0u8; 16];
    for (i, r) in raw.iter_mut().enumerate() {
        let t = std::str::from_utf8(&hex[2 * i..2 * i + 2]).unwrap();
        *r = u8::from_str_radix(t, 16).expect("GUID tidak valid");
    }
    let mut o = [0u8; 16];
    for i in 0..16 {
        o[i] = raw[ORD[i]];
    }
    o
}

/// GUID acak versi 4 dari 16 byte acak
pub fn v4(mut r: [u8; 16]) -> [u8; 16] {
    r[7] = (r[7] & 0x0F) | 0x40;
    r[8] = (r[8] & 0x3F) | 0x80;
    r
}

pub fn get32(p: &[u8]) -> u32 {
    u32::from_le_bytes(p[..4].try_into().unwrap())
}
pub fn get64(p: &[u8]) -> u64 {
    u64::from_le_bytes(p[..8].try_into().unwrap())
}
fn put32(p: &mut [u8], v: u32) {
    p[..4].copy_from_slice(&v.to_le_bytes());
}
fn put64(p: &mut [u8], v: u64) {
    p[..8].copy_from_slice(&v.to_le_bytes());
}
fn name16(p: &mut [u8], s: &str) {
    for (i, b) in s.bytes().take(36).enumerate() {
        p[2 * i] = b;
        p[2 * i + 1] = 0;
    }
}

/// satu penulisan ke disk: offset byte + isi
pub type Write = (u64, Vec<u8>);

#[derive(Debug, PartialEq)]
pub enum Error {
    NotGpt,
    PrimaryBad,
    BackupBad,
    TooSmall,
    NoSpace { free_mb: u64, need_mb: u64 },
    Full,
}

impl std::fmt::Display for Error {
    fn fmt(&self, f: &mut std::fmt::Formatter) -> std::fmt::Result {
        match self {
            Error::NotGpt => write!(f, "disk tidak memakai tabel partisi GPT"),
            Error::PrimaryBad => write!(f, "tabel GPT utama rusak (CRC tidak cocok)"),
            Error::BackupBad => write!(f, "tabel GPT cadangan rusak atau tidak cocok"),
            Error::TooSmall => write!(f, "disk terlalu kecil"),
            Error::NoSpace { free_mb, need_mb } => {
                write!(f, "ruang kosong terbesar {free_mb} MB, butuh minimal {need_mb} MB")
            }
            Error::Full => write!(f, "tabel GPT penuh"),
        }
    }
}

/// Tabel baru (ISI DISK LAMA HILANG): ESP `boot_mb` MiB "SENJA_BOOT" + data Linux "SENJA_DATA"
/// sisa disk, rata 1 MiB. `rnd` memberi 16 byte acak untuk tiap GUID.
pub fn new_table(bytes: u64, ss: u64, boot_mb: u64, mut rnd: impl FnMut() -> [u8; 16]) -> Result<(Vec<Write>, u64), Error> {
    let n = bytes / ss;
    let mib = 1_048_576 / ss;
    let (nent, esz) = (128u32, 128u32);
    let tsec = ((nent * esz) as u64 + ss - 1) / ss;
    let first = mib;
    let last_usable = n.checked_sub(1 + tsec + 1).ok_or(Error::TooSmall)?;
    let (p1s, p1e) = (first, first + boot_mb * mib - 1);
    let p2s = p1e + 1;
    let p2e = ((last_usable + 1) / mib * mib).saturating_sub(1);
    if boot_mb < 64 || p2e <= p2s + 256 * mib || bytes < 4 * 1_048_576 {
        return Err(Error::TooSmall);
    }

    let mut tab = vec![0u8; (tsec * ss) as usize];
    for (i, (t, s, e, name)) in [(EFI_SYSTEM, p1s, p1e, "SENJA_BOOT"), (LINUX_DATA, p2s, p2e, "SENJA_DATA")].into_iter().enumerate() {
        let x = &mut tab[i * esz as usize..(i + 1) * esz as usize];
        x[..16].copy_from_slice(&guid(t));
        x[16..32].copy_from_slice(&v4(rnd()));
        put64(&mut x[32..], s);
        put64(&mut x[40..], e);
        name16(&mut x[56..], name);
    }
    let tcrc = crc32(&tab[..(nent * esz) as usize]);
    let disk = v4(rnd());
    let hdr = |backup: bool| {
        let mut x = vec![0u8; ss as usize];
        x[..8].copy_from_slice(b"EFI PART");
        put32(&mut x[8..], 0x0001_0000);
        put32(&mut x[12..], 92);
        put64(&mut x[24..], if backup { n - 1 } else { 1 });
        put64(&mut x[32..], if backup { 1 } else { n - 1 });
        put64(&mut x[40..], first);
        put64(&mut x[48..], last_usable);
        x[56..72].copy_from_slice(&disk);
        put64(&mut x[72..], if backup { n - 1 - tsec } else { 2 });
        put32(&mut x[80..], nent);
        put32(&mut x[84..], esz);
        put32(&mut x[88..], tcrc);
        let c = crc32(&x[..92]);
        put32(&mut x[16..], c);
        x
    };
    // MBR pelindung
    let mut m = vec![0u8; ss as usize];
    {
        let pe = &mut m[446..462];
        pe[2] = 2; // CHS awal 0/0/2
        pe[4] = 0xEE;
        pe[5] = 0xFF;
        pe[6] = 0xFF;
        pe[7] = 0xFF;
        put32(&mut pe[8..], 1);
        put32(&mut pe[12..], (n - 1).min(0xFFFF_FFFF) as u32);
    }
    m[510] = 0x55;
    m[511] = 0xAA;

    let zero = vec![0u8; 1_048_576];
    let w = vec![
        // sisa tabel/boot sector lama: 1 MiB pertama dan terakhir
        (0, zero.clone()),
        (bytes - 1_048_576, zero),
        (0, m),
        (ss, hdr(false)),
        (2 * ss, tab.clone()),
        ((n - 1 - tsec) * ss, tab),
        ((n - 1) * ss, hdr(true)),
    ];
    Ok((w, (p2e - p2s + 1) / mib))
}

/// GPT yang sudah ada di disk (utama + cadangan, CRC diperiksa)
pub struct Gpt {
    pub ss: u64,
    pub first: u64,
    pub last: u64,
    pub nent: u32,
    pub esz: u32,
    hsz: usize,
    elba: u64,
    belba: u64,
    alt: u64,
    pub h: Vec<u8>,
    pub hb: Vec<u8>,
    pub tab: Vec<u8>,
}

pub struct Part {
    pub num: u32,
    pub start: u64,
    pub end: u64,
    pub kind: &'static str,
    pub name: String,
}

impl Gpt {
    /// `read(offset, len)` membaca dari disk berukuran `n` sektor
    pub fn read(ss: u64, n: u64, mut read: impl FnMut(u64, usize) -> std::io::Result<Vec<u8>>) -> Result<Gpt, Error> {
        let rd = |r: &mut dyn FnMut(u64, usize) -> std::io::Result<Vec<u8>>, o, l| r(o, l).map_err(|_| Error::NotGpt);
        let h = rd(&mut read, ss, ss as usize)?;
        if &h[..8] != b"EFI PART" {
            return Err(Error::NotGpt);
        }
        let hsz = get32(&h[12..]) as usize;
        if hsz < 92 || hsz > ss as usize {
            return Err(Error::PrimaryBad);
        }
        let hcrc = |x: &[u8]| {
            let mut t = x[..hsz].to_vec();
            t[16..20].fill(0);
            crc32(&t)
        };
        if hcrc(&h) != get32(&h[16..]) {
            return Err(Error::PrimaryBad);
        }
        let (first, last, elba, nent, esz) = (get64(&h[40..]), get64(&h[48..]), get64(&h[72..]), get32(&h[80..]), get32(&h[84..]));
        if esz < 128 || nent > 4096 {
            return Err(Error::PrimaryBad);
        }
        let tl = nent as usize * esz as usize;
        let tsec = (tl as u64 + ss - 1) / ss;
        let mut tab = rd(&mut read, elba * ss, (tsec * ss) as usize).map_err(|_| Error::PrimaryBad)?;
        if crc32(&tab[..tl]) != get32(&h[88..]) {
            return Err(Error::PrimaryBad);
        }
        tab.truncate((tsec * ss) as usize);
        let alt = get64(&h[32..]);
        if alt >= n {
            return Err(Error::BackupBad);
        }
        let hb = rd(&mut read, alt * ss, ss as usize).map_err(|_| Error::BackupBad)?;
        if &hb[..8] != b"EFI PART" || hcrc(&hb) != get32(&hb[16..]) || get32(&hb[88..]) != get32(&h[88..]) {
            return Err(Error::BackupBad);
        }
        let belba = get64(&hb[72..]);
        // header cadangan harus menunjuk balik: alternate_lba cocok, dan entri cadangan
        // tepat mendahului header cadangan di dalam disk (tanpa membiarkan LBA liar)
        if get64(&hb[24..]) != alt
            || belba == 0
            || belba.checked_add(tsec).map_or(true, |e| e > n)
            || alt.checked_sub(tsec) != Some(belba)
        {
            return Err(Error::BackupBad);
        }
        Ok(Gpt { ss, first, last, nent, esz, hsz, elba, belba, alt, h, hb, tab })
    }

    fn entry(&self, i: u32) -> &[u8] {
        let o = i as usize * self.esz as usize;
        &self.tab[o..o + self.esz as usize]
    }

    pub fn parts(&self) -> Vec<Part> {
        (0..self.nent)
            .filter(|&i| self.entry(i)[..16] != [0u8; 16])
            .map(|i| {
                let x = self.entry(i);
                let kind = KNOWN.iter().find(|(g, _)| guid(g) == x[..16]).map_or("lain", |k| k.1);
                let name = (0..36)
                    .map(|k| x[56 + 2 * k])
                    .take_while(|&c| c != 0)
                    .map(|c| if c > 32 && c < 128 { c as char } else { '_' })
                    .collect();
                Part { num: i + 1, start: get64(&x[32..]), end: get64(&x[40..]), kind, name }
            })
            .collect()
    }

    /// ruang kosong terbesar, rata 1 MiB: (awal, akhir inklusif, ukuran dalam sektor)
    pub fn largest_free(&self) -> (u64, u64, u64) {
        let mib = 1_048_576 / self.ss;
        let mut used: Vec<(u64, u64)> = self.parts().iter().map(|p| (p.start, p.end)).collect();
        used.sort();
        let mut best = (0, 0, 0);
        let mut pos = self.first;
        for (a, b) in used.iter().copied().chain([(self.last + 1, self.last + 1)]) {
            if a > pos {
                let s = pos.div_ceil(mib) * mib;
                let e = a.min(self.last + 1) / mib * mib; // akhir eksklusif
                if e > s && e - s > best.2 {
                    best = (s, e - 1, e - s);
                }
            }
            pos = pos.max(b + 1);
        }
        best
    }

    /// tambah partisi data Linux "SENJA_DATA" di ruang kosong terbesar
    pub fn add(&mut self, min_mb: u64, uniq: [u8; 16]) -> Result<(Vec<Write>, u32, u64, u64), Error> {
        let mib = 1_048_576 / self.ss;
        let (s, e, size) = self.largest_free();
        if size / mib < min_mb {
            return Err(Error::NoSpace { free_mb: size / mib, need_mb: min_mb });
        }
        let slot = (0..self.nent).find(|&i| self.entry(i)[..16] == [0u8; 16]).ok_or(Error::Full)?;
        let o = slot as usize * self.esz as usize;
        let x = &mut self.tab[o..o + self.esz as usize];
        x.fill(0);
        x[..16].copy_from_slice(&guid(LINUX_DATA));
        x[16..32].copy_from_slice(&v4(uniq));
        put64(&mut x[32..], s);
        put64(&mut x[40..], e);
        name16(&mut x[56..], "SENJA_DATA");
        let tcrc = crc32(&self.tab[..self.nent as usize * self.esz as usize]);
        for h in [&mut self.h, &mut self.hb] {
            put32(&mut h[88..], tcrc);
            h[16..20].fill(0);
            let c = crc32(&h[..self.hsz]);
            put32(&mut h[16..], c);
        }
        let ss = self.ss;
        // urutan aman: tabel + header cadangan, lalu tabel + header utama
        let w = vec![
            (self.belba * ss, self.tab.clone()),
            (self.alt * ss, self.hb.clone()),
            (self.elba * ss, self.tab.clone()),
            (ss, self.h.clone()),
        ];
        Ok((w, slot + 1, s, e))
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn crc32_known_vector() {
        assert_eq!(crc32(b"123456789"), 0xCBF4_3926);
    }

    #[test]
    fn guid_mixed_endian() {
        let g = guid(EFI_SYSTEM);
        assert_eq!(&g[..4], &[0x28, 0x73, 0x2A, 0xC1]);
        assert_eq!(&g[8..], &[0xBA, 0x4B, 0x00, 0xA0, 0xC9, 0x3E, 0xC9, 0x3B]);
    }

    /// disk dalam memori dari daftar penulisan
    fn apply(disk: &mut Vec<u8>, w: &[Write]) {
        for (o, b) in w {
            disk[*o as usize..*o as usize + b.len()].copy_from_slice(b);
        }
    }

    fn open(disk: &[u8]) -> Result<Gpt, Error> {
        Gpt::read(512, disk.len() as u64 / 512, |o, l| Ok(disk[o as usize..o as usize + l].to_vec()))
    }

    #[test]
    fn new_table_roundtrip_and_add() {
        let size = 2u64 << 30; // 2 GiB
        let mut disk = vec![0u8; size as usize];
        let mut k = 0u8;
        let (w, data_mb) = new_table(size, 512, 512, || {
            k += 1;
            [k; 16]
        })
        .unwrap();
        apply(&mut disk, &w);
        let g = open(&disk).unwrap();
        let p = g.parts();
        assert_eq!(p.len(), 2);
        assert_eq!((p[0].kind, p[0].name.as_str(), p[0].start), ("efi", "SENJA_BOOT", 2048));
        assert_eq!((p[1].kind, p[1].name.as_str()), ("linux", "SENJA_DATA"));
        assert_eq!((p[1].end - p[1].start + 1) / 2048, data_mb);
        // disk penuh: tidak ada ruang untuk partisi baru
        let mut g = g;
        assert!(matches!(g.add(4, [9; 16]), Err(Error::NoSpace { .. })));

        // hapus partisi 2 -> ruang kosong; --add mengisinya kembali, dan GPT tetap valid
        let mut disk2 = disk.clone();
        let ss = 512usize;
        let mut g2 = open(&disk2).unwrap();
        g2.tab[128..256].fill(0);
        let tc = crc32(&g2.tab[..128 * 128]);
        for (h, lba) in [(&mut g2.h, 1usize), (&mut g2.hb, size as usize / ss - 1)] {
            put32(&mut h[88..], tc);
            h[16..20].fill(0);
            let c = crc32(&h[..92]);
            put32(&mut h[16..], c);
            disk2[lba * ss..lba * ss + ss].copy_from_slice(h);
        }
        let t = g2.tab.clone();
        disk2[2 * ss..2 * ss + t.len()].copy_from_slice(&t);
        let b = (size as usize / ss - 1 - 32) * ss;
        disk2[b..b + t.len()].copy_from_slice(&t);
        let mut g3 = open(&disk2).unwrap();
        let (s, e, _) = g3.largest_free();
        assert_eq!((s, e), (p[1].start, p[1].end));
        let (w, slot, _, _) = g3.add(100, [7; 16]).unwrap();
        assert_eq!(slot, 2);
        apply(&mut disk2, &w);
        let g4 = open(&disk2).unwrap();
        assert_eq!(g4.parts()[1].name, "SENJA_DATA");
        assert_eq!(g4.largest_free().2, 0);
    }

    #[test]
    fn corrupt_header_is_rejected() {
        let size = 1u64 << 30;
        let mut disk = vec![0u8; size as usize];
        let (w, _) = new_table(size, 512, 64, || [1; 16]).unwrap();
        apply(&mut disk, &w);
        disk[600] ^= 1;
        assert!(matches!(open(&disk), Err(Error::PrimaryBad)));
        assert!(matches!(open(&vec![0u8; 1 << 20]), Err(Error::NotGpt)));
    }
}
