//! EFI_LOAD_OPTION (UEFI spec 3.1.3) dan BootOrder: logika murni tanpa I/O, supaya bisa diuji.

pub const LOAD_OPTION_ACTIVE: u32 = 1;

#[derive(Debug, Default, PartialEq)]
pub struct Entry {
    pub num: u16,
    pub active: bool,
    pub label: String,
    pub path: String,
    /// teks ringkas node HD(), mis. "HD(1,1a2b3c4d-...)"
    pub part: String,
    /// GUID unik partisi GPT di node HD(), bila ada
    pub guid: Option<[u8; 16]>,
}

/// UCS-2 little-endian sampai NUL -> ASCII (karakter non-ASCII jadi '?')
fn ucs2_ascii(s: &[u8]) -> String {
    s.chunks_exact(2)
        .map(|c| u16::from_le_bytes([c[0], c[1]]))
        .take_while(|&c| c != 0)
        .map(|c| if c < 128 { c as u8 as char } else { '?' })
        .collect()
}

fn ucs2(s: &str, out: &mut Vec<u8>) {
    for b in s.bytes().chain([0]) {
        out.extend_from_slice(&[b, 0]);
    }
}

pub fn parse(num: u16, d: &[u8]) -> Option<Entry> {
    if d.len() < 6 {
        return None;
    }
    let mut e = Entry { num, active: d[0] & 1 != 0, ..Default::default() };
    let fpl = u16::from_le_bytes([d[4], d[5]]) as usize;
    e.label = ucs2_ascii(&d[6..]);
    // lewati label (termasuk NUL)
    let mut i = 6;
    while i + 1 < d.len() && (d[i] | d[i + 1]) != 0 {
        i += 2;
    }
    i += 2;
    let end = (i + fpl).min(d.len());
    while i + 4 <= end {
        let (t, st, l) = (d[i], d[i + 1], u16::from_le_bytes([d[i + 2], d[i + 3]]) as usize);
        if l < 4 || i + l > end {
            break;
        }
        let n = &d[i..i + l];
        match (t, st) {
            (4, 1) if l >= 42 => {
                let pn = u32::from_le_bytes(n[4..8].try_into().unwrap());
                let g = &n[24..40];
                e.part = format!("HD({pn},{:02x}{:02x}{:02x}{:02x}-...)", g[3], g[2], g[1], g[0]);
                if n[40] == 2 && n[41] == 2 {
                    e.guid = Some(g.try_into().unwrap()); // GPT, tanda tangan GUID
                }
            }
            (4, 4) => e.path = ucs2_ascii(&n[4..]),
            (0x7F, 0xFF) => break,
            _ => {}
        }
        i += l;
    }
    Some(e)
}

/// Load option aktif: HD(pn, start, size, guid GPT) / File(path) / End.
/// `/` di path diubah menjadi `\`. Kosong bila path/node melampaui jangkauan u16
/// (panjang daftar device path & node File adalah u16) — pemanggil harus menolak.
pub fn encode(label: &str, pn: u32, start: u64, size: u64, guid: &[u8; 16], path: &str) -> Vec<u8> {
    let p0 = path.replace('/', "\\");
    // panjang node File dan daftar device path harus muat u16 (HD 42 + File + End 4)
    let Some(fl) = p0
        .len()
        .checked_add(1)
        .and_then(|l| l.checked_mul(2))
        .and_then(|l| l.checked_add(4))
        .filter(|f| *f <= u16::MAX as usize)
        .filter(|f| f.checked_add(42 + 4).is_some_and(|t| t <= u16::MAX as usize))
    else {
        return Vec::new();
    };
    let mut b = LOAD_OPTION_ACTIVE.to_le_bytes().to_vec();
    b.extend_from_slice(&[0, 0]); // panjang daftar device path, diisi di bawah
    ucs2(label, &mut b);
    let fp = b.len();
    b.extend_from_slice(&[4, 1, 42, 0]);
    b.extend_from_slice(&pn.to_le_bytes());
    b.extend_from_slice(&start.to_le_bytes());
    b.extend_from_slice(&size.to_le_bytes());
    b.extend_from_slice(guid);
    b.extend_from_slice(&[2, 2]);
    let p = p0;
    let fl = fl as u16;
    b.extend_from_slice(&[4, 4]);
    b.extend_from_slice(&fl.to_le_bytes());
    ucs2(&p, &mut b);
    b.extend_from_slice(&[0x7F, 0xFF, 4, 0]);
    let fpl = ((b.len() - fp) as u16).to_le_bytes();
    b[4..6].copy_from_slice(&fpl);
    b
}

pub fn order_from(d: &[u8]) -> Vec<u16> {
    d.chunks_exact(2).map(|c| u16::from_le_bytes([c[0], c[1]])).collect()
}

pub fn order_bytes(o: &[u16]) -> Vec<u8> {
    o.iter().flat_map(|v| v.to_le_bytes()).collect()
}

/// BootOrder dengan `num` di depan (`first`) atau di belakang, tanpa duplikat
pub fn order_with(o: &[u16], num: u16, first: bool) -> Vec<u16> {
    let rest = o.iter().copied().filter(|&v| v != num);
    if first {
        std::iter::once(num).chain(rest).collect()
    } else {
        rest.chain(std::iter::once(num)).collect()
    }
}

pub fn order_without(o: &[u16], num: u16) -> Vec<u16> {
    o.iter().copied().filter(|&v| v != num).collect()
}

/// nomor entri kosong terkecil
pub fn free_num(used: &[u16]) -> Option<u16> {
    (0..=u16::MAX).find(|n| !used.contains(n))
}

/// "Boot0001-8be4df61-93ca-11d2-aa0d-00e098032b8c" -> 1
pub fn boot_var_num(file: &str, guid: &str) -> Option<u16> {
    let (name, g) = file.split_once('-')?;
    let hex = name.strip_prefix("Boot")?;
    if hex.len() != 4 || !g.eq_ignore_ascii_case(guid) || !hex.bytes().all(|c| c.is_ascii_hexdigit()) {
        return None;
    }
    u16::from_str_radix(hex, 16).ok()
}

pub fn is_windows(e: &Entry) -> bool {
    e.path.to_ascii_lowercase().contains("\\microsoft\\boot\\bootmgfw.efi")
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn encode_parse_roundtrip() {
        let g: [u8; 16] = core::array::from_fn(|i| i as u8 + 0xA0);
        let b = encode("Senja Linux", 1, 2048, 1_048_576, &g, "/EFI/senja/senja.efi");
        // atribut aktif, panjang device path = HD(42) + File(4+2*21) + End(4)
        assert_eq!(&b[..4], &[1, 0, 0, 0]);
        assert_eq!(u16::from_le_bytes([b[4], b[5]]) as usize, 42 + 4 + 2 * 21 + 4);
        let e = parse(3, &b).unwrap();
        assert_eq!(e.num, 3);
        assert!(e.active);
        assert_eq!(e.label, "Senja Linux");
        assert_eq!(e.path, "\\EFI\\senja\\senja.efi");
        assert_eq!(e.part, "HD(1,a3a2a1a0-...)");
        assert_eq!(e.guid, Some(g));
        assert!(!is_windows(&e));
    }

    #[test]
    fn parse_truncated_is_safe() {
        let b = encode("Windows Boot Manager", 1, 2048, 204_800, &[1; 16], "\\EFI\\Microsoft\\Boot\\bootmgfw.efi");
        for n in 0..b.len() {
            let _ = parse(0, &b[..n]); // tidak boleh panik
        }
        assert!(is_windows(&parse(0, &b).unwrap()));
        assert!(parse(0, &b[..5]).is_none());
    }

    #[test]
    fn boot_order() {
        assert_eq!(order_with(&[1, 2, 3], 2, true), [2, 1, 3]);
        assert_eq!(order_with(&[1, 2, 3], 2, false), [1, 3, 2]);
        assert_eq!(order_with(&[], 7, false), [7]);
        assert_eq!(order_without(&[1, 2, 3], 1), [2, 3]);
        assert_eq!(order_from(&order_bytes(&[0x1234, 1])), [0x1234, 1]);
        assert_eq!(free_num(&[0, 1, 3]), Some(2));
    }

    #[test]
    fn var_names() {
        const G: &str = "8be4df61-93ca-11d2-aa0d-00e098032b8c";
        assert_eq!(boot_var_num("Boot000A-8BE4DF61-93CA-11D2-AA0D-00E098032B8C", G), Some(10));
        assert_eq!(boot_var_num("BootOrder-8be4df61-93ca-11d2-aa0d-00e098032b8c", G), None);
        assert_eq!(boot_var_num("Boot0001-00000000-0000-0000-0000-000000000000", G), None);
        assert_eq!(boot_var_num("Boot00G1-8be4df61-93ca-11d2-aa0d-00e098032b8c", G), None);
    }
}
