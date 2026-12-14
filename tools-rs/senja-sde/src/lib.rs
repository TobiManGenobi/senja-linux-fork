//! Pustaka statis Senja Desktop: fungsi `extern "C"` dari modul yang dipilih lewat fitur
//! (mixer_* dari senja-mixer, tc_* dari senja-termcore, font/teks dari senja-font, primitif
//! gambar dari senja-gfx, input evdev dari senja-input, keluaran layar dari senja-fb) ikut
//! diekspor apa adanya.

#[cfg(feature = "senja-fb")]
pub use senja_fb;
#[cfg(feature = "senja-font")]
pub use senja_font;
#[cfg(feature = "senja-gfx")]
pub use senja_gfx;
#[cfg(feature = "senja-input")]
pub use senja_input;
#[cfg(feature = "senja-mixer")]
pub use senja_mixer;
#[cfg(feature = "senja-termcore")]
pub use senja_termcore;
