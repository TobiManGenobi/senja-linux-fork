//! Struktur dan nomor ioctl kernel yang dipakai keluaran layar: DRM/KMS (drm.h, drm_mode.h),
//! fbdev (linux/fb.h) dan konsol (linux/kd.h). Tata letak sama dengan header C x86_64.

use libc::c_ulong;
use std::mem::size_of;

const fn ioc(dir: c_ulong, ty: u8, nr: c_ulong, size: usize) -> c_ulong {
    dir << 30 | (size as c_ulong) << 16 | (ty as c_ulong) << 8 | nr
}
const fn drm_iowr<T>(nr: c_ulong) -> c_ulong {
    ioc(3, b'd', nr, size_of::<T>())
}

#[repr(C)]
#[derive(Clone, Copy)]
pub struct DrmVersion {
    pub version_major: i32,
    pub version_minor: i32,
    pub version_patchlevel: i32,
    pub name_len: usize,
    pub name: *mut u8,
    pub date_len: usize,
    pub date: *mut u8,
    pub desc_len: usize,
    pub desc: *mut u8,
}

#[repr(C)]
#[derive(Clone, Copy, Default)]
pub struct DrmGetCap {
    pub capability: u64,
    pub value: u64,
}

#[repr(C)]
#[derive(Clone, Copy, Default)]
pub struct DrmWaitVblank {
    pub kind: u32,
    pub sequence: u32,
    pub signal: u64,
    pub _reply_tail: u64, // union dengan balasan 24 byte
}

#[repr(C)]
#[derive(Clone, Copy, Default)]
pub struct ModeCardRes {
    pub fb_id_ptr: u64,
    pub crtc_id_ptr: u64,
    pub connector_id_ptr: u64,
    pub encoder_id_ptr: u64,
    pub count_fbs: u32,
    pub count_crtcs: u32,
    pub count_connectors: u32,
    pub count_encoders: u32,
    pub min_width: u32,
    pub max_width: u32,
    pub min_height: u32,
    pub max_height: u32,
}

#[repr(C)]
#[derive(Clone, Copy, Default)]
pub struct ModeInfo {
    pub clock: u32,
    pub hdisplay: u16,
    pub hsync_start: u16,
    pub hsync_end: u16,
    pub htotal: u16,
    pub hskew: u16,
    pub vdisplay: u16,
    pub vsync_start: u16,
    pub vsync_end: u16,
    pub vtotal: u16,
    pub vscan: u16,
    pub vrefresh: u32,
    pub flags: u32,
    pub kind: u32,
    pub name: [u8; 32],
}

#[repr(C)]
#[derive(Clone, Copy, Default)]
pub struct ModeGetConnector {
    pub encoders_ptr: u64,
    pub modes_ptr: u64,
    pub props_ptr: u64,
    pub prop_values_ptr: u64,
    pub count_modes: u32,
    pub count_props: u32,
    pub count_encoders: u32,
    pub encoder_id: u32,
    pub connector_id: u32,
    pub connector_type: u32,
    pub connector_type_id: u32,
    pub connection: u32,
    pub mm_width: u32,
    pub mm_height: u32,
    pub subpixel: u32,
    pub pad: u32,
}

#[repr(C)]
#[derive(Clone, Copy, Default)]
pub struct ModeGetEncoder {
    pub encoder_id: u32,
    pub encoder_type: u32,
    pub crtc_id: u32,
    pub possible_crtcs: u32,
    pub possible_clones: u32,
}

#[repr(C)]
#[derive(Clone, Copy, Default)]
pub struct ModeCrtc {
    pub set_connectors_ptr: u64,
    pub count_connectors: u32,
    pub crtc_id: u32,
    pub fb_id: u32,
    pub x: u32,
    pub y: u32,
    pub gamma_size: u32,
    pub mode_valid: u32,
    pub mode: ModeInfo,
}

#[repr(C)]
#[derive(Clone, Copy, Default)]
pub struct ModeCreateDumb {
    pub height: u32,
    pub width: u32,
    pub bpp: u32,
    pub flags: u32,
    pub handle: u32,
    pub pitch: u32,
    pub size: u64,
}

#[repr(C)]
#[derive(Clone, Copy, Default)]
pub struct ModeMapDumb {
    pub handle: u32,
    pub pad: u32,
    pub offset: u64,
}

#[repr(C)]
#[derive(Clone, Copy, Default)]
pub struct ModeDestroyDumb {
    pub handle: u32,
}

#[repr(C)]
#[derive(Clone, Copy, Default)]
pub struct ModeFbCmd {
    pub fb_id: u32,
    pub width: u32,
    pub height: u32,
    pub pitch: u32,
    pub bpp: u32,
    pub depth: u32,
    pub handle: u32,
}

#[repr(C)]
#[derive(Clone, Copy, Default)]
pub struct ModeCrtcPageFlip {
    pub crtc_id: u32,
    pub fb_id: u32,
    pub flags: u32,
    pub reserved: u32,
    pub user_data: u64,
}

#[repr(C)]
#[derive(Clone, Copy, Default)]
pub struct DrmClipRect {
    pub x1: u16,
    pub y1: u16,
    pub x2: u16,
    pub y2: u16,
}

#[repr(C)]
#[derive(Clone, Copy, Default)]
pub struct ModeFbDirtyCmd {
    pub fb_id: u32,
    pub flags: u32,
    pub color: u32,
    pub num_clips: u32,
    pub clips_ptr: u64,
}

#[repr(C)]
#[derive(Clone, Copy, Default)]
pub struct ModeCursor {
    pub flags: u32,
    pub crtc_id: u32,
    pub x: i32,
    pub y: i32,
    pub width: u32,
    pub height: u32,
    pub handle: u32,
}

#[repr(C)]
#[derive(Clone, Copy, Default)]
pub struct ModeCursor2 {
    pub flags: u32,
    pub crtc_id: u32,
    pub x: i32,
    pub y: i32,
    pub width: u32,
    pub height: u32,
    pub handle: u32,
    pub hot_x: i32,
    pub hot_y: i32,
}

#[repr(C)]
#[derive(Clone, Copy, Default)]
pub struct DrmEvent {
    pub kind: u32,
    pub length: u32,
}

pub const DRM_IOCTL_VERSION: c_ulong = drm_iowr::<DrmVersion>(0x00);
pub const DRM_IOCTL_GET_CAP: c_ulong = drm_iowr::<DrmGetCap>(0x0c);
pub const DRM_IOCTL_SET_MASTER: c_ulong = ioc(0, b'd', 0x1e, 0);
pub const DRM_IOCTL_WAIT_VBLANK: c_ulong = drm_iowr::<DrmWaitVblank>(0x3a);
pub const DRM_IOCTL_MODE_GETRESOURCES: c_ulong = drm_iowr::<ModeCardRes>(0xa0);
pub const DRM_IOCTL_MODE_SETCRTC: c_ulong = drm_iowr::<ModeCrtc>(0xa2);
pub const DRM_IOCTL_MODE_CURSOR: c_ulong = drm_iowr::<ModeCursor>(0xa3);
pub const DRM_IOCTL_MODE_GETENCODER: c_ulong = drm_iowr::<ModeGetEncoder>(0xa6);
pub const DRM_IOCTL_MODE_GETCONNECTOR: c_ulong = drm_iowr::<ModeGetConnector>(0xa7);
pub const DRM_IOCTL_MODE_ADDFB: c_ulong = drm_iowr::<ModeFbCmd>(0xae);
pub const DRM_IOCTL_MODE_RMFB: c_ulong = drm_iowr::<u32>(0xaf);
pub const DRM_IOCTL_MODE_PAGE_FLIP: c_ulong = drm_iowr::<ModeCrtcPageFlip>(0xb0);
pub const DRM_IOCTL_MODE_DIRTYFB: c_ulong = drm_iowr::<ModeFbDirtyCmd>(0xb1);
pub const DRM_IOCTL_MODE_CREATE_DUMB: c_ulong = drm_iowr::<ModeCreateDumb>(0xb2);
pub const DRM_IOCTL_MODE_MAP_DUMB: c_ulong = drm_iowr::<ModeMapDumb>(0xb3);
pub const DRM_IOCTL_MODE_DESTROY_DUMB: c_ulong = drm_iowr::<ModeDestroyDumb>(0xb4);
pub const DRM_IOCTL_MODE_CURSOR2: c_ulong = drm_iowr::<ModeCursor2>(0xbb);

pub const DRM_CAP_DUMB_BUFFER: u64 = 0x1;
pub const DRM_CAP_CURSOR_WIDTH: u64 = 0x8;
pub const DRM_CAP_CURSOR_HEIGHT: u64 = 0x9;
pub const DRM_MODE_PAGE_FLIP_EVENT: u32 = 0x01;
pub const DRM_EVENT_FLIP_COMPLETE: u32 = 0x02;
pub const DRM_MODE_CURSOR_BO: u32 = 0x01;
pub const DRM_MODE_CURSOR_MOVE: u32 = 0x02;
pub const DRM_MODE_TYPE_PREFERRED: u32 = 1 << 3;
pub const DRM_MODE_TYPE_USERDEF: u32 = 1 << 5;
pub const DRM_MODE_CONNECTOR_LVDS: u32 = 7;
pub const DRM_MODE_CONNECTOR_EDP: u32 = 14;
pub const DRM_MODE_CONNECTOR_DSI: u32 = 16;
pub const DRM_VBLANK_RELATIVE: u32 = 0x1;
pub const DRM_VBLANK_HIGH_CRTC_SHIFT: u32 = 1;
pub const DRM_VBLANK_HIGH_CRTC_MASK: u32 = 0x3e;

/* ------------------------------------------------------------------ fbdev */
#[repr(C)]
#[derive(Clone, Copy, Default)]
pub struct FbBitfield {
    pub offset: u32,
    pub length: u32,
    pub msb_right: u32,
}

#[repr(C)]
#[derive(Clone, Copy, Default)]
pub struct FbVarScreeninfo {
    pub xres: u32,
    pub yres: u32,
    pub xres_virtual: u32,
    pub yres_virtual: u32,
    pub xoffset: u32,
    pub yoffset: u32,
    pub bits_per_pixel: u32,
    pub grayscale: u32,
    pub red: FbBitfield,
    pub green: FbBitfield,
    pub blue: FbBitfield,
    pub transp: FbBitfield,
    pub nonstd: u32,
    pub activate: u32,
    pub height: u32,
    pub width: u32,
    pub accel_flags: u32,
    pub pixclock: u32,
    pub left_margin: u32,
    pub right_margin: u32,
    pub upper_margin: u32,
    pub lower_margin: u32,
    pub hsync_len: u32,
    pub vsync_len: u32,
    pub sync: u32,
    pub vmode: u32,
    pub rotate: u32,
    pub colorspace: u32,
    pub reserved: [u32; 4],
}

#[repr(C)]
#[derive(Clone, Copy, Default)]
pub struct FbFixScreeninfo {
    pub id: [u8; 16],
    pub smem_start: u64,
    pub smem_len: u32,
    pub kind: u32,
    pub type_aux: u32,
    pub visual: u32,
    pub xpanstep: u16,
    pub ypanstep: u16,
    pub ywrapstep: u16,
    pub line_length: u32,
    pub mmio_start: u64,
    pub mmio_len: u32,
    pub accel: u32,
    pub capabilities: u16,
    pub reserved: [u16; 2],
}

pub const FBIOGET_VSCREENINFO: c_ulong = 0x4600;
pub const FBIOPUT_VSCREENINFO: c_ulong = 0x4601;
pub const FBIOGET_FSCREENINFO: c_ulong = 0x4602;
pub const KDSETMODE: c_ulong = 0x4b3a;
pub const KD_TEXT: libc::c_int = 0;
pub const KD_GRAPHICS: libc::c_int = 1;

#[cfg(test)]
mod tests {
    use super::*;
    use std::mem::offset_of;

    #[test]
    fn layouts_match_c() {
        assert_eq!(size_of::<DrmVersion>(), 64);
        assert_eq!(size_of::<DrmWaitVblank>(), 24);
        assert_eq!(size_of::<ModeCardRes>(), 64);
        assert_eq!(size_of::<ModeInfo>(), 68);
        assert_eq!(size_of::<ModeGetConnector>(), 80);
        assert_eq!(size_of::<ModeCrtc>(), 104);
        assert_eq!(size_of::<ModeCreateDumb>(), 32);
        assert_eq!(size_of::<ModeCursor2>(), 36);
        assert_eq!(size_of::<FbVarScreeninfo>(), 160);
        assert_eq!(size_of::<FbFixScreeninfo>(), 80);
        assert_eq!(offset_of!(FbFixScreeninfo, line_length), 48);
        assert_eq!(offset_of!(FbFixScreeninfo, mmio_start), 56);
        assert_eq!(DRM_IOCTL_MODE_GETRESOURCES, 0xc040_64a0);
        assert_eq!(DRM_IOCTL_MODE_SETCRTC, 0xc068_64a2);
        assert_eq!(DRM_IOCTL_MODE_PAGE_FLIP, 0xc018_64b0);
        assert_eq!(DRM_IOCTL_SET_MASTER, 0x641e);
        assert_eq!(DRM_IOCTL_MODE_CURSOR2, 0xc024_64bb);
    }
}
