//! Clipboard and text injection into the active window.
//!
//! Ported from `desktop_text_input.cpp` / `desktop_paste.h` for Windows.

#[cfg(target_os = "windows")]
mod windows;
#[cfg(target_os = "windows")]
pub(crate) use windows::wait_for_modifiers;
#[cfg(target_os = "windows")]
pub use windows::{
    TextOutputOptions, clipboard_text, output_text, paste_shortcut, send_enter_key,
    set_clipboard_text, type_text,
};

#[cfg(not(target_os = "windows"))]
mod unsupported;
#[cfg(not(target_os = "windows"))]
pub use unsupported::{
    TextOutputOptions, clipboard_text, output_text, paste_shortcut, send_enter_key,
    set_clipboard_text, type_text,
};
