//! Clipboard and text injection into the active window.
//!
//! Ported from `desktop_text_input.cpp` / `desktop_paste.h` for Windows.

#[cfg(target_os = "windows")]
mod windows;
#[cfg(target_os = "windows")]
pub(crate) use windows::wait_for_modifiers;

#[cfg(target_os = "linux")]
mod linux;
#[cfg(target_os = "linux")]
pub use linux::{
    TextOutputOptions, clipboard_text, output_text, paste_shortcut, send_copy_shortcut,
    send_enter_key, set_clipboard_text, type_text,
};
#[cfg(target_os = "windows")]
pub use windows::{
    TextOutputOptions, clipboard_text, output_text, paste_shortcut, send_enter_key,
    set_clipboard_text, type_text,
};

#[cfg(not(any(target_os = "windows", target_os = "linux")))]
mod unsupported;
#[cfg(not(any(target_os = "windows", target_os = "linux")))]
pub use unsupported::{
    TextOutputOptions, clipboard_text, output_text, paste_shortcut, send_enter_key,
    set_clipboard_text, type_text,
};
