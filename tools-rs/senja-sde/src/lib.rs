//! Pustaka statis Senja Desktop: fungsi `extern "C"` dari modul yang dipilih lewat fitur
//! (mixer_* dari senja-mixer, tc_* dari senja-termcore) ikut diekspor apa adanya.

#[cfg(feature = "senja-mixer")]
pub use senja_mixer;
#[cfg(feature = "senja-termcore")]
pub use senja_termcore;
