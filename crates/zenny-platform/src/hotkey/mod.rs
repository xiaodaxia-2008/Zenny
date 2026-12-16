//! Global hotkey registration.
//!
//! Mirrors `desktop_hotkey.cpp`: a shortcut string is parsed and registered
//! with the desktop, and a callback runs on every press. Windows is implemented
//! with `RegisterHotKey` on a dedicated message-loop thread.

#[cfg(target_os = "windows")]
mod windows;
#[cfg(target_os = "windows")]
pub use windows::{HotkeyListener, parse_shortcut};

#[cfg(target_os = "linux")]
mod linux;
#[cfg(target_os = "linux")]
pub use linux::{HotkeyListener, parse_shortcut};

#[cfg(not(any(target_os = "windows", target_os = "linux")))]
mod unsupported;
#[cfg(not(any(target_os = "windows", target_os = "linux")))]
pub use unsupported::{HotkeyListener, parse_shortcut};
