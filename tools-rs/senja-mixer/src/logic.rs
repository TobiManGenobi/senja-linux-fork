//! Keputusan mixer tanpa I/O: kartu terbaik, kontrol volume utama, konversi persen,
//! dan rencana saat boot. Sama persis dengan desktop/src/mixer.c.

#[derive(Clone, Debug, PartialEq)]
pub struct Elem {
    pub name: String,
    pub integer: bool, // false: BOOLEAN
    pub count: usize,
    pub min: i64,
    pub max: i64,
}

/// skor kartu: analog (HDA/USB) dengan "Master" lebih baik, HDMI paling akhir
pub fn card_score(elems: &[Elem], name: &str, longname: &str) -> i32 {
    let mut score = 0;
    let mut outs = 0;
    for e in elems {
        let n = e.name.as_str();
        if n == "Master Playback Volume" {
            score += 4;
        }
        if n.starts_with("Headphone Playback") || n.starts_with("Speaker Playback") {
            score += 2;
        }
        if n.contains("Playback Volume") {
            outs += 1;
        }
    }
    if outs == 0 {
        score -= 5;
    }
    if name.contains("HDMI") || longname.contains("HDMI") {
        score -= 10;
    }
    score
}

/// kartu dengan skor tertinggi (yang pertama bila sama); masukan: (nomor, skor)
pub fn best_card(scores: &[(i32, i32)]) -> Option<i32> {
    let mut best = None;
    let mut best_score = -100;
    for &(c, s) in scores {
        if s > best_score {
            best_score = s;
            best = Some(c);
        }
    }
    best
}

const MAIN: [&str; 5] = ["Master", "PCM", "Speaker", "Headphone", "Front"];

fn find(elems: &[Elem], name: &str) -> Option<usize> {
    elems.iter().position(|e| e.name == name)
}

/// kontrol volume utama: (indeks, awalan nama mis. "Master")
pub fn main_vol(elems: &[Elem]) -> Option<(usize, String)> {
    for m in MAIN {
        if let Some(i) = find(elems, &format!("{m} Playback Volume")) {
            return Some((i, m.to_string()));
        }
    }
    // mis. kartu USB: "<nama> Playback Volume"
    elems.iter().enumerate().find_map(|(i, e)| {
        let p = e.name.find(" Playback Volume")?;
        e.integer.then(|| (i, e.name[..p].to_string()))
    })
}

pub fn main_switch(elems: &[Elem]) -> Option<usize> {
    let (_, pre) = main_vol(elems)?;
    find(elems, &format!("{pre} Playback Switch"))
}

pub fn pct_to_raw(e: &Elem, pct: i32) -> i64 {
    e.min + ((e.max - e.min) * pct as i64 + 50) / 100
}

pub fn raw_to_pct(e: &Elem, v: i64) -> i32 {
    if e.max <= e.min {
        return 0;
    }
    (((v - e.min) * 100 + (e.max - e.min) / 2) / (e.max - e.min)) as i32
}

/// volume dari nilai tiap kanal (rata-rata, dibulatkan ke bawah seperti C)
pub fn volume_of(e: &Elem, vals: &[i64]) -> i32 {
    let n = e.count.max(1);
    raw_to_pct(e, vals.iter().take(n).sum::<i64>() / n as i64)
}

fn skip_name(n: &str) -> bool {
    const NO: [&str; 14] = [
        "Mic", "Line", "CD", "Aux", "Beep", "PC Speaker", "Loopback", "Phone", "Front Mic", "Rear Mic", "Internal Mic",
        "Headset Mic", "Dock Mic", "Video",
    ];
    NO.iter().any(|p| n.starts_with(p))
}

/// saat boot: nyalakan semua keluaran (HDA bawaannya bisu), volume awal, rekaman 80%.
/// Hasil: (indeks elemen, nilai untuk semua kanalnya), dalam urutan elemen.
pub fn init_plan(elems: &[Elem], vol: i32) -> Vec<(usize, i64)> {
    let mv = main_vol(elems).map(|m| m.0);
    let mut plan = Vec::new();
    for (i, e) in elems.iter().enumerate() {
        let n = e.name.as_str();
        if n.contains("Playback Switch") && !skip_name(n) {
            plan.push((i, 1));
        } else if n.contains("Playback Volume") && !skip_name(n) {
            plan.push((i, pct_to_raw(e, if Some(i) == mv { vol } else { 100 })));
        } else if n == "Capture Switch" {
            plan.push((i, 1));
        } else if n == "Capture Volume" {
            plan.push((i, pct_to_raw(e, 80)));
        }
    }
    plan
}

#[cfg(test)]
mod tests {
    use super::*;

    fn int(name: &str, max: i64) -> Elem {
        Elem { name: name.into(), integer: true, count: 2, min: 0, max }
    }
    fn sw(name: &str) -> Elem {
        Elem { name: name.into(), integer: false, count: 2, min: 0, max: 1 }
    }

    /// kontrol khas codec HDA Realtek
    fn hda() -> Vec<Elem> {
        vec![
            int("Headphone Playback Volume", 87),
            sw("Headphone Playback Switch"),
            int("Master Playback Volume", 87),
            sw("Master Playback Switch"),
            int("Mic Playback Volume", 31),
            sw("Mic Playback Switch"),
            int("Capture Volume", 63),
            sw("Capture Switch"),
            sw("Beep Playback Switch"),
        ]
    }

    #[test]
    fn hdmi_loses_to_analog() {
        let hdmi = vec![sw("IEC958 Playback Switch")];
        assert_eq!(card_score(&hda(), "HDA Intel PCH", "HDA Intel PCH at 0xf7f10000"), 4 + 2 + 2);
        assert_eq!(card_score(&hdmi, "HDA Intel HDMI", ""), -15);
        assert_eq!(best_card(&[(0, -15), (1, 8)]), Some(1));
        assert_eq!(best_card(&[(0, 3), (1, 3)]), Some(0));
        assert_eq!(best_card(&[]), None);
    }

    #[test]
    fn main_volume_choice() {
        let e = hda();
        assert_eq!(main_vol(&e), Some((2, "Master".into())));
        assert_eq!(main_switch(&e), Some(3));
        // kartu USB: nama bebas, harus INTEGER
        let usb = vec![sw("Foo Playback Volume"), int("UMC204HD Playback Volume", 127), sw("UMC204HD Playback Switch")];
        assert_eq!(main_vol(&usb), Some((1, "UMC204HD".into())));
        assert_eq!(main_switch(&usb), Some(2));
        assert_eq!(main_vol(&[sw("Capture Switch")]), None);
    }

    #[test]
    fn percent_conversion_rounds_like_c() {
        let e = int("Master Playback Volume", 87);
        assert_eq!((pct_to_raw(&e, 0), pct_to_raw(&e, 50), pct_to_raw(&e, 100)), (0, 44, 87));
        assert_eq!((raw_to_pct(&e, 0), raw_to_pct(&e, 44), raw_to_pct(&e, 87)), (0, 51, 100));
        for p in 0..=100 {
            let back = raw_to_pct(&e, pct_to_raw(&e, p));
            assert!((back - p).abs() <= 1, "{p} -> {back}");
        }
        let neg = Elem { min: -10239, max: 0, ..e.clone() };
        assert_eq!(pct_to_raw(&neg, 70), -3072); // -10239 + (10239*70+50)/100
        assert_eq!(raw_to_pct(&Elem { max: 0, ..e.clone() }, 5), 0);
        assert_eq!(volume_of(&e, &[44, 43]), raw_to_pct(&e, 43));
    }

    #[test]
    fn boot_plan_unmutes_outputs_only() {
        let p = init_plan(&hda(), 70);
        assert_eq!(p, vec![(0, 87), (1, 1), (2, pct_to_raw(&int("", 87), 70)), (3, 1), (6, 50), (7, 1)]);
    }
}
