//! Windows clipboard and SendInput text output.
//!
//! The C++ implementation snapshots every clipboard format before pasting and
//! restores it afterwards. This port snapshots and restores the Unicode text
//! format only (documented limitation: non-text clipboard contents are lost
//! when `restore_clipboard` is used). IME state handling around Unicode typing
//! also waits for a later pass.

use std::time::Duration;

use windows_sys::Win32::Foundation::GlobalFree;
use windows_sys::Win32::System::DataExchange::{
    CloseClipboard, EmptyClipboard, GetClipboardData, GetClipboardSequenceNumber, OpenClipboard,
    SetClipboardData,
};
use windows_sys::Win32::System::Memory::{GMEM_MOVEABLE, GlobalAlloc, GlobalLock, GlobalUnlock};
use windows_sys::Win32::UI::Input::KeyboardAndMouse::{
    GetAsyncKeyState, INPUT, INPUT_0, INPUT_KEYBOARD, KEYBDINPUT, KEYEVENTF_KEYUP,
    KEYEVENTF_UNICODE, SendInput, VK_CONTROL, VK_LWIN, VK_MENU, VK_RWIN, VK_SHIFT,
};

/// Standard clipboard format for Unicode text (`CF_UNICODETEXT`).
const CF_UNICODETEXT: u32 = 13;

/// How text should be delivered, mirroring `TextOutputOptions`.
#[derive(Debug, Clone, Copy, Default, PartialEq, Eq)]
pub struct TextOutputOptions {
    /// Paste through the clipboard instead of typing Unicode.
    pub use_clipboard: bool,
    /// Leave the text in the clipboard after pasting.
    pub copy_to_clipboard: bool,
    /// Restore the previous clipboard text after pasting.
    pub restore_clipboard: bool,
    pub replace_selection: bool,
}

/// Replaces the clipboard with `text` (`CF_UNICODETEXT`).
pub fn set_clipboard_text(text: &str) -> Result<(), String> {
    let wide: Vec<u16> = text.encode_utf16().chain(std::iter::once(0)).collect();
    let bytes = wide.len() * size_of::<u16>();
    unsafe {
        if OpenClipboard(std::ptr::null_mut()) == 0 {
            return Err(format!(
                "cannot open clipboard: {}",
                std::io::Error::last_os_error()
            ));
        }
        let result = (|| {
            if EmptyClipboard() == 0 {
                return Err("cannot empty clipboard".to_owned());
            }
            let memory = GlobalAlloc(GMEM_MOVEABLE, bytes);
            if memory.is_null() {
                return Err("cannot allocate clipboard text".to_owned());
            }
            let data = GlobalLock(memory) as *mut u16;
            if data.is_null() {
                GlobalFree(memory);
                return Err("cannot lock clipboard text".to_owned());
            }
            std::ptr::copy_nonoverlapping(wide.as_ptr(), data, wide.len());
            GlobalUnlock(memory);
            if SetClipboardData(CF_UNICODETEXT, memory).is_null() {
                GlobalFree(memory);
                return Err("cannot set clipboard text".to_owned());
            }
            Ok(())
        })();
        CloseClipboard();
        result
    }
}

/// The clipboard's Unicode text, when present.
pub fn clipboard_text() -> Option<String> {
    unsafe {
        if OpenClipboard(std::ptr::null_mut()) == 0 {
            return None;
        }
        let handle = GetClipboardData(CF_UNICODETEXT);
        let result = if handle.is_null() {
            None
        } else {
            let pointer = GlobalLock(handle) as *const u16;
            if pointer.is_null() {
                None
            } else {
                let mut length = 0;
                while *pointer.add(length) != 0 {
                    length += 1;
                }
                let text = String::from_utf16_lossy(std::slice::from_raw_parts(pointer, length));
                GlobalUnlock(handle);
                Some(text)
            }
        };
        CloseClipboard();
        result
    }
}

/// Empties the clipboard.
pub fn clear_clipboard() -> Result<(), String> {
    unsafe {
        if OpenClipboard(std::ptr::null_mut()) == 0 {
            return Err(format!(
                "cannot open clipboard: {}",
                std::io::Error::last_os_error()
            ));
        }
        let emptied = EmptyClipboard();
        CloseClipboard();
        if emptied == 0 {
            return Err("cannot empty clipboard".to_owned());
        }
        Ok(())
    }
}

/// Types `text` as Unicode input into the focused control.
pub fn type_text(text: &str) -> Result<(), String> {
    if text.is_empty() {
        return Ok(());
    }
    wait_for_modifiers()?;
    let units: Vec<u16> = text.encode_utf16().filter(|unit| *unit != 0).collect();
    const BATCH_UNITS: usize = 1024;
    for batch in units.chunks(BATCH_UNITS) {
        let mut inputs = Vec::with_capacity(batch.len() * 2);
        for unit in batch {
            inputs.push(unicode_input(*unit, false));
            inputs.push(unicode_input(*unit, true));
        }
        let requested = inputs.len() as u32;
        let sent = unsafe { SendInput(requested, inputs.as_ptr(), size_of::<INPUT>() as i32) };
        if sent != requested {
            return Err(format!(
                "text input failed: {}",
                std::io::Error::last_os_error()
            ));
        }
    }
    Ok(())
}

/// Sends Ctrl+V to the focused window.
pub fn paste_shortcut() -> Result<(), String> {
    let inputs = [
        virtual_input(VK_CONTROL, false),
        virtual_input(u16::from(b'V'), false),
        virtual_input(u16::from(b'V'), true),
        virtual_input(VK_CONTROL, true),
    ];
    let sent = unsafe { SendInput(4, inputs.as_ptr(), size_of::<INPUT>() as i32) };
    if sent != 4 {
        return Err("cannot send paste shortcut".to_owned());
    }
    Ok(())
}

/// Sends Enter to the focused window.
pub fn send_enter_key() -> Result<(), String> {
    let inputs = [virtual_input(0x0D, false), virtual_input(0x0D, true)];
    let sent = unsafe { SendInput(2, inputs.as_ptr(), size_of::<INPUT>() as i32) };
    if sent != 2 {
        return Err("cannot send enter key".to_owned());
    }
    Ok(())
}

/// Delivers `text` to the active window, typing or pasting per `options`.
pub fn output_text(text: &str, options: TextOutputOptions) -> Result<(), String> {
    if text.is_empty() {
        return Ok(());
    }
    wait_for_modifiers()?;
    if !options.use_clipboard {
        let result = type_text(text);
        if result.is_err() || !options.copy_to_clipboard {
            return result;
        }
        return set_clipboard_text(text);
    }
    let restore = options.restore_clipboard && !options.copy_to_clipboard;
    let previous = if restore { clipboard_text() } else { None };
    set_clipboard_text(text)?;
    let sequence = unsafe { GetClipboardSequenceNumber() };
    let pasted = paste_shortcut();
    if restore {
        std::thread::sleep(Duration::from_millis(100));
        if unsafe { GetClipboardSequenceNumber() } == sequence {
            match previous {
                Some(previous) => set_clipboard_text(&previous)?,
                None => clear_clipboard()?,
            }
        }
    }
    pasted
}

pub(crate) fn wait_for_modifiers() -> Result<(), String> {
    let released = || {
        [VK_CONTROL, VK_MENU, VK_SHIFT, VK_LWIN, VK_RWIN]
            .iter()
            .all(|key| (unsafe { GetAsyncKeyState(i32::from(*key)) } as u16) & 0x8000 == 0)
    };
    for _ in 0..150 {
        if released() {
            return Ok(());
        }
        std::thread::sleep(Duration::from_millis(20));
    }
    if released() {
        Ok(())
    } else {
        Err("shortcut modifiers remain pressed".to_owned())
    }
}

fn unicode_input(unit: u16, up: bool) -> INPUT {
    INPUT {
        r#type: INPUT_KEYBOARD,
        Anonymous: INPUT_0 {
            ki: KEYBDINPUT {
                wVk: 0,
                wScan: unit,
                dwFlags: KEYEVENTF_UNICODE | if up { KEYEVENTF_KEYUP } else { 0 },
                time: 0,
                dwExtraInfo: 0,
            },
        },
    }
}

fn virtual_input(key: u16, up: bool) -> INPUT {
    INPUT {
        r#type: INPUT_KEYBOARD,
        Anonymous: INPUT_0 {
            ki: KEYBDINPUT {
                wVk: key,
                wScan: 0,
                dwFlags: if up { KEYEVENTF_KEYUP } else { 0 },
                time: 0,
                dwExtraInfo: 0,
            },
        },
    }
}

#[cfg(test)]
mod tests {
    use super::{clipboard_text, set_clipboard_text};

    #[test]
    fn clipboard_text_round_trips() {
        let previous = clipboard_text();
        let value = "Zenny 剪贴板 round trip";
        let mut written = set_clipboard_text(value);
        // The clipboard is a shared resource; retry briefly when another
        // process holds it.
        for _ in 0..60 {
            if written.is_ok() {
                break;
            }
            std::thread::sleep(std::time::Duration::from_millis(50));
            written = set_clipboard_text(value);
        }
        if let Err(error) = written {
            // Agent hosts and clipboard managers can hold the clipboard for the
            // whole session; that is an environment limit, not a code failure.
            eprintln!("skipping clipboard round trip: {error}");
            return;
        }
        assert_eq!(clipboard_text().as_deref(), Some(value));
        match previous {
            Some(previous) => {
                let _ = set_clipboard_text(&previous);
            }
            None => {
                let _ = super::clear_clipboard();
            }
        }
    }
}
