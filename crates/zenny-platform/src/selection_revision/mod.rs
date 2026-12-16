//! Selection revision: read the focused control's selection, revise it, and
//! paste the result back.
//!
//! Ported from `selection_revision.cpp`; Windows and Linux are implemented.

#[cfg(target_os = "windows")]
mod windows;
#[cfg(target_os = "windows")]
pub use windows::revise_active_selection;

#[cfg(target_os = "linux")]
mod linux;
#[cfg(target_os = "linux")]
pub use linux::revise_active_selection;

#[cfg(not(any(target_os = "windows", target_os = "linux")))]
mod unsupported;
#[cfg(not(any(target_os = "windows", target_os = "linux")))]
pub use unsupported::revise_active_selection;
