//! Placeholder for platforms whose text output is not ported yet.

/// How text should be delivered.
#[derive(Debug, Clone, Copy, Default, PartialEq, Eq)]
pub struct TextOutputOptions {
    pub use_clipboard: bool,
    pub copy_to_clipboard: bool,
    pub restore_clipboard: bool,
    pub replace_selection: bool,
}

pub fn set_clipboard_text(_text: &str) -> Result<(), String> {
    Err("text output is not supported on this platform yet".to_owned())
}

pub fn clipboard_text() -> Option<String> {
    None
}

pub fn type_text(_text: &str) -> Result<(), String> {
    Err("text output is not supported on this platform yet".to_owned())
}

pub fn paste_shortcut() -> Result<(), String> {
    Err("text output is not supported on this platform yet".to_owned())
}

pub fn send_enter_key() -> Result<(), String> {
    Err("text output is not supported on this platform yet".to_owned())
}

pub fn output_text(_text: &str, _options: TextOutputOptions) -> Result<(), String> {
    Err("text output is not supported on this platform yet".to_owned())
}
