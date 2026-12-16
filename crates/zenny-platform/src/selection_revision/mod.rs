//! Selection revision: read the focused control's selection, revise it, and
//! paste the result back.
//!
//! Ported from `windows/selection_revision.cpp`.

#[cfg(target_os = "windows")]
mod windows;
#[cfg(target_os = "windows")]
pub use windows::revise_active_selection;

#[cfg(not(target_os = "windows"))]
mod unsupported;
#[cfg(not(target_os = "windows"))]
pub use unsupported::revise_active_selection;
