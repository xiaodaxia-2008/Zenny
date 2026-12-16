//! Windows selection revision with whole-clipboard preservation.

use std::time::{Duration, Instant};

use windows_sys::Win32::Foundation::{GlobalFree, HGLOBAL, HWND};
use windows_sys::Win32::System::DataExchange::{
    CloseClipboard, EmptyClipboard, EnumClipboardFormats, GetClipboardData,
    GetClipboardSequenceNumber, OpenClipboard, SetClipboardData,
};
use windows_sys::Win32::System::Memory::{
    GMEM_MOVEABLE, GlobalAlloc, GlobalLock, GlobalSize, GlobalUnlock,
};
use windows_sys::Win32::UI::Input::KeyboardAndMouse::{
    INPUT, INPUT_KEYBOARD, KEYBDINPUT, KEYEVENTF_KEYUP, SendInput, VK_CONTROL,
};
use windows_sys::Win32::UI::WindowsAndMessaging::{
    GUITHREADINFO, GetForegroundWindow, GetGUIThreadInfo, GetWindowThreadProcessId,
};

use crate::text_input::{TextOutputOptions, output_text, wait_for_modifiers};

const CF_UNICODETEXT: u32 = 13;
const CF_BITMAP: u32 = 2;
const CF_METAFILEPICT: u32 = 3;
const CF_PALETTE: u32 = 9;
const CF_ENHMETAFILE: u32 = 14;
const CF_OWNERDISPLAY: u32 = 0x80;
const CF_GDIOBJFIRST: u32 = 0x300;
const CF_GDIOBJLAST: u32 = 0x3FF;

/// A copy of every clipboard format that can be preserved.
struct ClipboardSnapshot {
    data: Vec<(u32, HGLOBAL)>,
}

impl Drop for ClipboardSnapshot {
    fn drop(&mut self) {
        for (_, memory) in &self.data {
            if !memory.is_null() {
                unsafe { GlobalFree(*memory) };
            }
        }
    }
}

fn open_clipboard() -> bool {
    for _ in 0..10 {
        if unsafe { OpenClipboard(std::ptr::null_mut()) } != 0 {
            return true;
        }
        std::thread::sleep(Duration::from_millis(20));
    }
    false
}

fn capture_clipboard(snapshot: &mut ClipboardSnapshot) -> Result<(), String> {
    if !open_clipboard() {
        return Err("cannot open clipboard".to_owned());
    }
    let mut format = 0u32;
    let mut result = Ok(());
    loop {
        format = unsafe { EnumClipboardFormats(format) };
        if format == 0 {
            break;
        }
        if matches!(
            format,
            CF_BITMAP | CF_METAFILEPICT | CF_PALETTE | CF_ENHMETAFILE | CF_OWNERDISPLAY
        ) || (CF_GDIOBJFIRST..=CF_GDIOBJLAST).contains(&format)
        {
            result = Err("clipboard contains data that cannot be safely preserved".to_owned());
            break;
        }
        let source = unsafe { GetClipboardData(format) };
        let size = if source.is_null() {
            0
        } else {
            unsafe { GlobalSize(source) }
        };
        if size == 0 {
            result = Err("clipboard contains data that cannot be safely preserved".to_owned());
            break;
        }
        let copy = unsafe { GlobalAlloc(GMEM_MOVEABLE, size) };
        let from = unsafe { GlobalLock(source) };
        let to = if copy.is_null() {
            std::ptr::null_mut()
        } else {
            unsafe { GlobalLock(copy) }
        };
        if from.is_null() || to.is_null() {
            if !from.is_null() {
                unsafe { GlobalUnlock(source) };
            }
            if !to.is_null() {
                unsafe { GlobalUnlock(copy) };
            }
            if !copy.is_null() {
                unsafe { GlobalFree(copy) };
            }
            result = Err("clipboard contains data that cannot be safely preserved".to_owned());
            break;
        }
        unsafe {
            std::ptr::copy_nonoverlapping(from.cast::<u8>(), to.cast::<u8>(), size);
            GlobalUnlock(source);
            GlobalUnlock(copy);
        }
        snapshot.data.push((format, copy));
    }
    unsafe { CloseClipboard() };
    result
}

fn restore_clipboard(snapshot: &mut ClipboardSnapshot) -> bool {
    if !open_clipboard() {
        return false;
    }
    let mut ok = unsafe { EmptyClipboard() } != 0;
    for (format, memory) in &mut snapshot.data {
        let handle = unsafe { SetClipboardData(*format, *memory) };
        if handle.is_null() {
            ok = false;
        } else {
            *memory = std::ptr::null_mut();
        }
    }
    unsafe { CloseClipboard() };
    ok
}

fn focused_control(window: HWND) -> HWND {
    unsafe {
        let thread = GetWindowThreadProcessId(window, std::ptr::null_mut());
        let mut info: GUITHREADINFO = std::mem::zeroed();
        info.cbSize = size_of::<GUITHREADINFO>() as u32;
        if thread != 0 && GetGUIThreadInfo(thread, &mut info) != 0 {
            info.hwndFocus
        } else {
            std::ptr::null_mut()
        }
    }
}

fn send_copy() -> bool {
    let inputs = [
        key_input(VK_CONTROL, false),
        key_input(u16::from(b'C'), false),
        key_input(u16::from(b'C'), true),
        key_input(VK_CONTROL, true),
    ];
    unsafe { SendInput(4, inputs.as_ptr(), size_of::<INPUT>() as i32) == 4 }
}

fn key_input(key: u16, up: bool) -> INPUT {
    let mut input: INPUT = unsafe { std::mem::zeroed() };
    input.r#type = INPUT_KEYBOARD;
    input.Anonymous.ki = KEYBDINPUT {
        wVk: key,
        wScan: 0,
        dwFlags: if up { KEYEVENTF_KEYUP } else { 0 },
        time: 0,
        dwExtraInfo: 0,
    };
    input
}

fn clipboard_text() -> Result<String, String> {
    if !open_clipboard() {
        return Err("cannot open clipboard".to_owned());
    }
    let handle = unsafe { GetClipboardData(CF_UNICODETEXT) };
    if handle.is_null() {
        unsafe { CloseClipboard() };
        return Err("selection is not text".to_owned());
    }
    let wide = unsafe { GlobalLock(handle) } as *const u16;
    if wide.is_null() {
        unsafe { CloseClipboard() };
        return Err("cannot read clipboard text".to_owned());
    }
    let mut length = 0usize;
    unsafe {
        while *wide.add(length) != 0 {
            length += 1;
        }
    }
    let text = String::from_utf16_lossy(unsafe { std::slice::from_raw_parts(wide, length) });
    unsafe {
        GlobalUnlock(handle);
        CloseClipboard();
    }
    Ok(text)
}

fn copy_selection() -> Result<String, String> {
    let sequence = unsafe { GetClipboardSequenceNumber() };
    if !send_copy() {
        return Err("cannot send copy shortcut".to_owned());
    }
    let deadline = Instant::now() + Duration::from_millis(1500);
    while unsafe { GetClipboardSequenceNumber() } == sequence {
        if Instant::now() >= deadline {
            return Err("the focused control did not copy text".to_owned());
        }
        std::thread::sleep(Duration::from_millis(20));
    }
    clipboard_text()
}

fn read_selection() -> Result<String, String> {
    let mut snapshot = ClipboardSnapshot { data: Vec::new() };
    capture_clipboard(&mut snapshot)?;
    let text = copy_selection();
    if !restore_clipboard(&mut snapshot) {
        return Err("cannot restore clipboard".to_owned());
    }
    text
}

fn trim(text: &str) -> &str {
    text.trim_matches(|character| matches!(character, ' ' | '\t' | '\r' | '\n'))
}

/// Reads the focused control's selection, passes it to `revise`, and types the
/// revised text back when the target and selection are unchanged.
pub fn revise_active_selection(
    revise: impl FnOnce(&str) -> Result<String, String>,
    options: TextOutputOptions,
) -> Result<(), String> {
    if wait_for_modifiers().is_err() {
        return Err("shortcut modifiers remain pressed".to_owned());
    }
    let window = unsafe { GetForegroundWindow() };
    if window.is_null() {
        return Err("no foreground window".to_owned());
    }
    let focus = focused_control(window);
    if focus.is_null() {
        return Err("no focused control".to_owned());
    }
    let selection = read_selection()?;
    if trim(&selection).is_empty() {
        return Err("no selected text".to_owned());
    }
    let revised = revise(&selection)?;
    let text = trim(&revised);
    if text.is_empty() || text == selection {
        return Ok(());
    }
    if unsafe { GetForegroundWindow() } != window || focused_control(window) != focus {
        return Err("target window changed during revision".to_owned());
    }
    let current = read_selection()?;
    if current != selection {
        return Err("selection changed during revision".to_owned());
    }
    output_text(text, options).map_err(|error| format!("revision input: {error}"))
}

#[cfg(test)]
mod tests {
    use super::trim;

    #[test]
    fn trims_only_ascii_whitespace() {
        assert_eq!(trim("  hello\r\n"), "hello");
        assert_eq!(trim("\t\n "), "");
        assert_eq!(trim("中文"), "中文");
    }
}
