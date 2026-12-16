//! Per-user writable data directory shared by the GUI and CLI.
//!
//! Ported from `src/core/*/app_data_dir.cpp`. `ZENNY_DATA_DIR` overrides the
//! location on every platform.

#[cfg(target_os = "windows")]
mod windows;
#[cfg(target_os = "windows")]
pub use windows::app_data_dir;

#[cfg(target_os = "linux")]
mod linux;
#[cfg(target_os = "linux")]
pub use linux::app_data_dir;

#[cfg(target_os = "macos")]
mod macos;
#[cfg(target_os = "macos")]
pub use macos::app_data_dir;
