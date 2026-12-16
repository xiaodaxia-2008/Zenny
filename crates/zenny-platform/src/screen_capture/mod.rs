//! Screen capture of the window under the cursor.
//!
//! Ported from `screen_capture.cpp`. The UIA text extraction
//! (`readContextWindowText`) is not ported yet; it needs the COM automation
//! interfaces, which join with the accessibility phase.

#[cfg(target_os = "windows")]
mod windows;
#[cfg(target_os = "windows")]
pub use windows::{capture_context_window, read_context_window_text};

#[cfg(not(target_os = "windows"))]
mod unsupported;
#[cfg(not(target_os = "windows"))]
pub use unsupported::{capture_context_window, read_context_window_text};
