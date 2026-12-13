//! Struktur dan ioctl antarmuka kernel ALSA (sound/asound.h), x86_64.
//! Ukuran, offset dan nomor ioctl dicocokkan dengan header kernel (lihat tes di bawah).
#![allow(dead_code)]

use std::os::fd::RawFd;

pub const CTL_CARD_INFO: libc::c_ulong = 0x8178_5501;
pub const CTL_ELEM_LIST: libc::c_ulong = 0xC050_5510;
pub const CTL_ELEM_INFO: libc::c_ulong = 0xC110_5511;
pub const CTL_ELEM_READ: libc::c_ulong = 0xC4C8_5512;
pub const CTL_ELEM_WRITE: libc::c_ulong = 0xC4C8_5513;
pub const PCM_HW_PARAMS: libc::c_ulong = 0xC260_4111;
pub const PCM_SW_PARAMS: libc::c_ulong = 0xC088_4113;
pub const PCM_PREPARE: libc::c_ulong = 0x0000_4140;
pub const PCM_WRITEI_FRAMES: libc::c_ulong = 0x4018_4150;
pub const PCM_DRAIN: libc::c_ulong = 0x0000_4144;

pub const IFACE_MIXER: i32 = 2;
pub const TYPE_BOOLEAN: i32 = 1;
pub const TYPE_INTEGER: i32 = 2;

#[repr(C)]
#[derive(Clone, Copy)]
pub struct ElemId {
    pub numid: u32,
    pub iface: i32,
    pub device: u32,
    pub subdevice: u32,
    pub name: [u8; 44],
    pub index: u32,
}

#[repr(C)]
pub struct ElemList {
    pub offset: u32,
    pub space: u32,
    pub used: u32,
    pub count: u32,
    pub pids: *mut ElemId,
    pub reserved: [u8; 50],
}

#[repr(C)]
pub struct CardInfo {
    pub card: i32,
    pub pad: i32,
    pub id: [u8; 16],
    pub driver: [u8; 16],
    pub name: [u8; 32],
    pub longname: [u8; 80],
    pub reserved: [u8; 16],
    pub mixername: [u8; 80],
    pub components: [u8; 128],
}

#[repr(C)]
pub struct ElemInfo {
    pub id: ElemId,
    pub kind: i32,
    pub access: u32,
    pub count: u32,
    pub owner: i32,
    /// union value: untuk INTEGER: [min, max, step] sebagai long
    pub value: [i64; 16],
    pub tail: [u8; 64],
}

#[repr(C)]
pub struct ElemValue {
    pub id: ElemId,
    pub indirect: u32,
    pub pad: u32,
    /// union value: integer.value[128] (long)
    pub value: [i64; 128],
    pub tail: [u8; 128],
}

#[repr(C)]
#[derive(Clone, Copy)]
pub struct Mask {
    pub bits: [u32; 8],
}

#[repr(C)]
#[derive(Clone, Copy)]
pub struct Interval {
    pub min: u32,
    pub max: u32,
    /// bitfield: openmin:1 openmax:1 integer:1 empty:1
    pub flags: u32,
}
pub const INTERVAL_INTEGER: u32 = 1 << 2;

#[repr(C)]
pub struct HwParams {
    pub flags: u32,
    pub masks: [Mask; 8], // 3 dipakai + 5 cadangan
    pub intervals: [Interval; 21], // 12 dipakai + 9 cadangan
    pub rmask: u32,
    pub cmask: u32,
    pub info: u32,
    pub msbits: u32,
    pub rate_num: u32,
    pub rate_den: u32,
    pub tail: [u64; 9], // fifo_size, sync, reserved
}
pub const MASK_FIRST: usize = 0;
pub const MASK_LAST: usize = 2;
pub const INTERVAL_FIRST: usize = 8;
pub const INTERVAL_LAST: usize = 19;
pub const PARAM_ACCESS: usize = 0;
pub const PARAM_FORMAT: usize = 1;
pub const PARAM_SUBFORMAT: usize = 2;
pub const PARAM_SAMPLE_BITS: usize = 8;
pub const PARAM_FRAME_BITS: usize = 9;
pub const PARAM_CHANNELS: usize = 10;
pub const PARAM_RATE: usize = 11;
pub const PARAM_PERIOD_SIZE: usize = 13;
pub const PARAM_PERIODS: usize = 15;
pub const ACCESS_RW_INTERLEAVED: u32 = 3;
pub const FORMAT_S16_LE: u32 = 2;
pub const SUBFORMAT_STD: u32 = 0;

#[repr(C)]
pub struct SwParams {
    pub tstamp_mode: i32,
    pub period_step: u32,
    pub sleep_min: u32,
    pub avail_min: u64,
    pub xfer_align: u64,
    pub start_threshold: u64,
    pub stop_threshold: u64,
    pub silence_threshold: u64,
    pub silence_size: u64,
    pub boundary: u64,
    pub proto: u32,
    pub tstamp_type: u32,
    pub reserved: [u8; 56],
}

#[repr(C)]
pub struct XferI {
    pub result: isize,
    pub buf: *mut libc::c_void,
    pub frames: u64,
}

/// struktur ALSA berisi angka dan array saja: nol adalah nilai awal yang sah (seperti memset di C)
pub fn zeroed<T>() -> T {
    unsafe { std::mem::zeroed() }
}

/// ioctl dengan argumen struktur; Err berisi errno
pub fn ioctl<T>(fd: RawFd, req: libc::c_ulong, arg: *mut T) -> Result<(), i32> {
    if unsafe { libc::ioctl(fd, req as _, arg) } < 0 {
        Err(std::io::Error::last_os_error().raw_os_error().unwrap_or(0))
    } else {
        Ok(())
    }
}

/// string C dari array byte (sampai NUL)
pub fn cstr(b: &[u8]) -> String {
    let n = b.iter().position(|&c| c == 0).unwrap_or(b.len());
    String::from_utf8_lossy(&b[..n]).into_owned()
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::mem::{offset_of, size_of};

    // angka dari header kernel 6.18 (sound/asound.h) di sysroot build, x86_64
    #[test]
    fn layout_matches_kernel_header() {
        assert_eq!(size_of::<ElemId>(), 64);
        assert_eq!(offset_of!(ElemId, name), 16);
        assert_eq!(offset_of!(ElemId, index), 60);
        assert_eq!(size_of::<ElemList>(), 80);
        assert_eq!(offset_of!(ElemList, pids), 16);
        assert_eq!(size_of::<CardInfo>(), 376);
        assert_eq!(offset_of!(CardInfo, id), 8);
        assert_eq!(offset_of!(CardInfo, name), 40);
        assert_eq!(offset_of!(CardInfo, longname), 72);
        assert_eq!(size_of::<ElemInfo>(), 272);
        assert_eq!(offset_of!(ElemInfo, kind), 64);
        assert_eq!(offset_of!(ElemInfo, count), 72);
        assert_eq!(offset_of!(ElemInfo, value), 80);
        assert_eq!(size_of::<ElemValue>(), 1224);
        assert_eq!(offset_of!(ElemValue, value), 72);
        assert_eq!(size_of::<HwParams>(), 608);
        assert_eq!(offset_of!(HwParams, masks), 4);
        assert_eq!(offset_of!(HwParams, intervals), 260);
        assert_eq!(offset_of!(HwParams, rmask), 512);
        assert_eq!(offset_of!(HwParams, cmask), 516);
        assert_eq!(offset_of!(HwParams, info), 520);
        assert_eq!(size_of::<SwParams>(), 136);
        assert_eq!(offset_of!(SwParams, period_step), 4);
        assert_eq!(offset_of!(SwParams, avail_min), 16);
        assert_eq!(offset_of!(SwParams, start_threshold), 32);
        assert_eq!(offset_of!(SwParams, stop_threshold), 40);
        assert_eq!(offset_of!(SwParams, boundary), 64);
        assert_eq!(size_of::<XferI>(), 24);
        assert_eq!(offset_of!(XferI, buf), 8);
        assert_eq!(offset_of!(XferI, frames), 16);
        assert_eq!((size_of::<Mask>(), size_of::<Interval>()), (32, 12));
    }

    /// _IOR/_IOWR('U'/'A', nr, ukuran struktur) harus sama dengan konstanta di atas
    #[test]
    fn ioctl_numbers_match_struct_sizes() {
        let io = |dir: u64, ty: u8, nr: u8, sz: usize| ((dir << 30) | ((sz as u64) << 16) | ((ty as u64) << 8) | nr as u64) as libc::c_ulong;
        assert_eq!(io(2, b'U', 0x01, size_of::<CardInfo>()), CTL_CARD_INFO);
        assert_eq!(io(3, b'U', 0x10, size_of::<ElemList>()), CTL_ELEM_LIST);
        assert_eq!(io(3, b'U', 0x11, size_of::<ElemInfo>()), CTL_ELEM_INFO);
        assert_eq!(io(3, b'U', 0x12, size_of::<ElemValue>()), CTL_ELEM_READ);
        assert_eq!(io(3, b'U', 0x13, size_of::<ElemValue>()), CTL_ELEM_WRITE);
        assert_eq!(io(3, b'A', 0x11, size_of::<HwParams>()), PCM_HW_PARAMS);
        assert_eq!(io(3, b'A', 0x13, size_of::<SwParams>()), PCM_SW_PARAMS);
        assert_eq!(io(1, b'A', 0x50, size_of::<XferI>()), PCM_WRITEI_FRAMES);
    }
}
