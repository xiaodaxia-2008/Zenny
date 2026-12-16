//! Global hotkey registration.
//!
//! Mirrors `desktop_hotkey.cpp`: a shortcut string is parsed and registered
//! with the desktop, and a callback runs on every press. Windows is implemented
//! with `RegisterHotKey` on a dedicated message-loop thread.

#[cfg(target_os = "windows")]
mod windows;
#[cfg(target_os = "windows")]
pub use windows::{HotkeyListener, parse_shortcut};

#[cfg(not(target_os = "windows"))]
mod unsupported;
#[cfg(not(target_os = "windows"))]
pub use unsupported::{HotkeyListener, parse_shortcut};
