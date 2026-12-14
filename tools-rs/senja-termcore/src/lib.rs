//! Inti emulator terminal Senja Desktop dalam Rust, dengan API C yang sama
//! dengan desktop/src/termcore.h (tc_*). Logika ada di modul `term`.

pub mod term;

use std::ffi::{c_char, c_int};
use std::ptr;
use term::{Cell, Term};

/// Sama dengan TState di termcore.h.
#[repr(C)]
pub struct TState {
    pub cols: c_int,
    pub rows: c_int,
    pub cx: c_int,
    pub cy: c_int,
    pub alt: c_int,
    pub sb_n: c_int,
    pub view: c_int,
    pub cursor_vis: c_int,
    pub appcursor: c_int,
    pub bracket: c_int,
}

#[no_mangle]
pub extern "C" fn tc_new(cols: c_int, rows: c_int) -> *mut Term {
    // NULL bila alokasi gagal, sesuai kontrak di termcore.h (tanpa abort)
    match Term::new(cols, rows) {
        Some(t) => Box::into_raw(Box::new(t)),
        None => ptr::null_mut(),
    }
}

/// # Safety
/// `t` berasal dari tc_new (atau NULL) dan tidak dipakai lagi sesudahnya.
#[no_mangle]
pub unsafe extern "C" fn tc_free(t: *mut Term) {
    if !t.is_null() {
        drop(Box::from_raw(t));
    }
}

/// # Safety
/// `t` dari tc_new; `buf` menunjuk `len` byte yang sah.
#[no_mangle]
pub unsafe extern "C" fn tc_feed(t: *mut Term, buf: *const u8, len: c_int) {
    if t.is_null() || buf.is_null() || len <= 0 {
        return;
    }
    (*t).feed(std::slice::from_raw_parts(buf, len as usize));
}

/// # Safety
/// `t` dari tc_new.
#[no_mangle]
pub unsafe extern "C" fn tc_resize(t: *mut Term, cols: c_int, rows: c_int) -> c_int {
    if t.is_null() {
        return -1;
    }
    if (*t).resize(cols, rows) { 0 } else { -1 }
}

/// # Safety
/// `t` dari tc_new; `s` menunjuk TState.
#[no_mangle]
pub unsafe extern "C" fn tc_state(t: *const Term, s: *mut TState) {
    if t.is_null() || s.is_null() {
        return;
    }
    let t = &*t;
    *s = TState {
        cols: t.cols,
        rows: t.rows,
        cx: t.cx,
        cy: t.cy,
        alt: t.alt as c_int,
        sb_n: t.sb_len() as c_int,
        view: t.view,
        cursor_vis: t.cursor_vis as c_int,
        appcursor: t.appcursor as c_int,
        bracket: t.bracket as c_int,
    };
}

/// # Safety
/// `t` dari tc_new. Penunjuk berlaku sampai pemanggilan tc_* berikutnya yang mengubah `t`.
#[no_mangle]
pub unsafe extern "C" fn tc_row(t: *const Term, y: c_int) -> *const Cell {
    if t.is_null() {
        return ptr::null();
    }
    (*t).row(y).map_or(ptr::null(), |r| r.as_ptr())
}

/// # Safety
/// `t` dari tc_new; `w` menunjuk int. Penunjuk berlaku seperti tc_row.
#[no_mangle]
pub unsafe extern "C" fn tc_sb_line(t: *const Term, i: c_int, w: *mut c_int) -> *const Cell {
    let l = if t.is_null() { None } else { (*t).sb_line(i) };
    if !w.is_null() {
        *w = l.map_or(0, |l| l.len() as c_int);
    }
    l.map_or(ptr::null(), |l| l.as_ptr())
}

/// # Safety
/// `t` dari tc_new.
#[no_mangle]
pub unsafe extern "C" fn tc_title(t: *const Term) -> *const c_char {
    static EMPTY: u8 = 0;
    if t.is_null() {
        return &EMPTY as *const u8 as *const c_char;
    }
    (*t).title().as_ptr() as *const c_char
}

/// # Safety
/// `t` dari tc_new; `buf` menampung `cap` byte.
#[no_mangle]
pub unsafe extern "C" fn tc_reply(t: *mut Term, buf: *mut c_char, cap: c_int) -> c_int {
    if t.is_null() || buf.is_null() || cap <= 0 {
        return 0;
    }
    let r = (*t).take_reply(cap as usize);
    ptr::copy_nonoverlapping(r.as_ptr(), buf as *mut u8, r.len());
    r.len() as c_int
}

/// # Safety
/// `t` dari tc_new.
#[no_mangle]
pub unsafe extern "C" fn tc_take_sel_reset(t: *mut Term) -> c_int {
    if t.is_null() {
        return 0;
    }
    (*t).take_sel_reset() as c_int
}

/// # Safety
/// `t` dari tc_new.
#[no_mangle]
pub unsafe extern "C" fn tc_set_view(t: *mut Term, view: c_int) {
    if !t.is_null() {
        (*t).set_view(view);
    }
}

/// # Safety
/// `t` dari tc_new.
#[no_mangle]
pub unsafe extern "C" fn tc_clear_scrollback(t: *mut Term) {
    if !t.is_null() {
        (*t).clear_scrollback();
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::mem::{offset_of, size_of};

    #[test]
    fn c_layout() {
        assert_eq!(size_of::<Cell>(), 16);
        assert_eq!(offset_of!(Cell, attr), 12);
        assert_eq!(size_of::<TState>(), 40);
    }

    #[test]
    fn ffi_roundtrip() {
        unsafe {
            let t = tc_new(10, 2);
            let s = b"\x1b]0;hi\x07ab\x1b[6n";
            tc_feed(t, s.as_ptr(), s.len() as c_int);
            let mut st = std::mem::zeroed::<TState>();
            tc_state(t, &mut st);
            assert_eq!((st.cols, st.rows, st.cx, st.cy, st.cursor_vis), (10, 2, 2, 0, 1));
            assert_eq!((*tc_row(t, 0)).ch, 'a' as u32);
            assert!(tc_row(t, 2).is_null());
            let mut w = 7;
            assert!(tc_sb_line(t, 0, &mut w).is_null());
            assert_eq!(w, 0);
            assert_eq!(std::ffi::CStr::from_ptr(tc_title(t)).to_bytes(), b"hi");
            let mut b = [0 as c_char; 4];
            assert_eq!(tc_reply(t, b.as_mut_ptr(), 4), 4);
            assert_eq!(tc_reply(t, b.as_mut_ptr(), 4), 2); // sisa "3R"
            tc_free(t);
        }
    }
}
