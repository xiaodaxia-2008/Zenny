//! Windows screen capture (GDI) and UIA accessibility text.

use std::ffi::c_void;

use windows_sys::Win32::Foundation::{POINT, RECT};
use windows_sys::Win32::Graphics::Gdi::{
    BITMAPINFO, BITMAPINFOHEADER, BitBlt, CAPTUREBLT, CreateCompatibleDC, CreateDIBSection,
    DIB_RGB_COLORS, DeleteDC, DeleteObject, GetDC, HDC, ReleaseDC, SRCCOPY, SelectObject,
};
use windows_sys::Win32::UI::WindowsAndMessaging::{
    GA_ROOT, GetAncestor, GetCursorPos, GetSystemMetrics, GetWindowRect, SM_CXVIRTUALSCREEN,
    SM_CYVIRTUALSCREEN, SM_XVIRTUALSCREEN, SM_YVIRTUALSCREEN, WindowFromPoint,
};

/// Captures the visible rectangle of the top-level window under the cursor as
/// a 32-bit BMP, the same format the C++ code produces.
pub fn capture_context_window() -> Result<Vec<u8>, String> {
    unsafe {
        let mut point = POINT { x: 0, y: 0 };
        if GetCursorPos(&mut point) == 0 {
            return Err("cannot get cursor position".to_owned());
        }
        let window = GetAncestor(WindowFromPoint(point), GA_ROOT);
        let mut rect = RECT::default();
        if window.is_null() || GetWindowRect(window, &mut rect) == 0 {
            return Err("cannot locate window under cursor".to_owned());
        }
        let virtual_x = GetSystemMetrics(SM_XVIRTUALSCREEN);
        let virtual_y = GetSystemMetrics(SM_YVIRTUALSCREEN);
        let x = rect.left.max(virtual_x);
        let y = rect.top.max(virtual_y);
        let right = rect
            .right
            .min(virtual_x + GetSystemMetrics(SM_CXVIRTUALSCREEN));
        let bottom = rect
            .bottom
            .min(virtual_y + GetSystemMetrics(SM_CYVIRTUALSCREEN));
        let width = right - x;
        let height = bottom - y;
        if width <= 0 || height <= 0 || i64::from(width) * i64::from(height) > 40_000_000 {
            return Err("invalid window capture bounds".to_owned());
        }
        let screen = GetDC(std::ptr::null_mut());
        if screen.is_null() {
            return Err("cannot open screen device".to_owned());
        }
        let result = capture_region(screen, x, y, width, height);
        ReleaseDC(std::ptr::null_mut(), screen);
        result
    }
}

unsafe fn capture_region(
    screen: HDC,
    x: i32,
    y: i32,
    width: i32,
    height: i32,
) -> Result<Vec<u8>, String> {
    unsafe {
        let dc = CreateCompatibleDC(screen);
        if dc.is_null() {
            return Err("cannot create screenshot device context".to_owned());
        }
        let result = (|| {
            let mut info: BITMAPINFO = std::mem::zeroed();
            info.bmiHeader.biSize = size_of::<BITMAPINFOHEADER>() as u32;
            info.bmiHeader.biWidth = width;
            info.bmiHeader.biHeight = -height;
            info.bmiHeader.biPlanes = 1;
            info.bmiHeader.biBitCount = 32;
            info.bmiHeader.biCompression = 0; // BI_RGB
            let mut pixels: *mut c_void = std::ptr::null_mut();
            let bitmap = CreateDIBSection(
                screen,
                &info,
                DIB_RGB_COLORS,
                &mut pixels,
                std::ptr::null_mut(),
                0,
            );
            if bitmap.is_null() || pixels.is_null() {
                return Err("cannot allocate screenshot".to_owned());
            }
            let previous = SelectObject(dc, bitmap);
            let result = if previous.is_null() || previous as isize == -1 {
                Err("cannot select screenshot bitmap".to_owned())
            } else {
                let copied = BitBlt(dc, 0, 0, width, height, screen, x, y, SRCCOPY | CAPTUREBLT);
                if copied == 0 {
                    Err("screen capture failed".to_owned())
                } else {
                    let pixel_bytes = width as usize * height as usize * 4;
                    let header = std::slice::from_raw_parts(
                        std::ptr::addr_of!(info.bmiHeader).cast::<u8>(),
                        size_of::<BITMAPINFOHEADER>(),
                    );
                    let file_size = 14 + header.len() + pixel_bytes;
                    let mut output = Vec::with_capacity(file_size);
                    output.extend_from_slice(b"BM");
                    output.extend_from_slice(&(file_size as u32).to_le_bytes());
                    output.extend_from_slice(&[0u8; 4]);
                    output.extend_from_slice(&((14 + header.len()) as u32).to_le_bytes());
                    output.extend_from_slice(header);
                    output.extend_from_slice(std::slice::from_raw_parts(
                        pixels.cast::<u8>(),
                        pixel_bytes,
                    ));
                    Ok(output)
                }
            };
            if !previous.is_null() && previous as isize != -1 {
                SelectObject(dc, previous);
            }
            DeleteObject(bitmap);
            result
        })();
        DeleteDC(dc);
        result
    }
}

#[cfg(test)]
mod capture_tests {
    use super::capture_context_window;

    #[test]
    fn captures_a_bmp_of_the_window_under_the_cursor() {
        let bmp = match capture_context_window() {
            Ok(bmp) => bmp,
            Err(error) => {
                // No window under the cursor (locked screen, headless session).
                eprintln!("skipping screen capture: {error}");
                return;
            }
        };
        assert_eq!(&bmp[0..2], b"BM");
        assert!(bmp.len() > 54);
        let width = i32::from_le_bytes(bmp[18..22].try_into().unwrap());
        let height = i32::from_le_bytes(bmp[22..26].try_into().unwrap());
        assert!(width > 0 && height < 0);
        let file_size = u32::from_le_bytes(bmp[2..6].try_into().unwrap()) as usize;
        assert_eq!(file_size, bmp.len());
    }
}

// --- UIA accessibility text ------------------------------------------------

use std::collections::{HashSet, VecDeque};

use windows::Win32::Foundation::{HWND as UiaHwnd, POINT as UiaPoint};
use windows::Win32::System::Com::{
    CLSCTX_INPROC_SERVER, COINIT_MULTITHREADED, CoCreateInstance, CoInitializeEx, CoUninitialize,
};
use windows::Win32::UI::Accessibility::{
    CUIAutomation, IUIAutomation, IUIAutomationElement, IUIAutomationTextPattern,
    IUIAutomationValuePattern, UIA_TextPatternId, UIA_ValuePatternId,
};
use windows::Win32::UI::WindowsAndMessaging::{
    GA_ROOT as UIA_GA_ROOT, GetAncestor as UiaGetAncestor, GetCursorPos as UiaGetCursorPos,
    GetForegroundWindow, WindowFromPoint as UiaWindowFromPoint,
};

const MAX_NODES: usize = 350;
const MAX_DEPTH: i32 = 12;
const MAX_BYTES: usize = 12_000;
const RPC_E_CHANGED_MODE: u32 = 0x8001_0106;

/// Reads readable text from the focused window through the UI Automation tree,
/// with the same node, depth and byte limits as the C++ implementation.
pub fn read_context_window_text() -> Result<String, String> {
    unsafe {
        let initialized = CoInitializeEx(None, COINIT_MULTITHREADED);
        let need_uninitialize = if initialized.is_ok() {
            true
        } else if initialized.0 as u32 == RPC_E_CHANGED_MODE {
            false
        } else {
            return Err(format!(
                "cannot initialize COM for UIA: 0x{:08X}",
                initialized.0 as u32
            ));
        };
        let _com_guard = ComGuard(need_uninitialize);

        let uia: IUIAutomation = CoCreateInstance(&CUIAutomation, None, CLSCTX_INPROC_SERVER)
            .map_err(|error| format!("cannot create IUIAutomation instance: {error}"))?;
        let mut target: UiaHwnd = GetForegroundWindow();
        if target.is_invalid() {
            let mut point = UiaPoint { x: 0, y: 0 };
            if UiaGetCursorPos(&mut point).is_ok() {
                target = UiaGetAncestor(UiaWindowFromPoint(point), UIA_GA_ROOT);
            }
        }
        if target.is_invalid() {
            return Err("no foreground window for UIA".to_owned());
        }
        let root = uia
            .ElementFromHandle(target)
            .map_err(|error| format!("cannot resolve UIA root element: {error}"))?;
        let walker = uia
            .ControlViewWalker()
            .map_err(|error| format!("cannot get UIA control view walker: {error}"))?;

        let mut queue: VecDeque<(IUIAutomationElement, i32)> = VecDeque::new();
        queue.push_back((root, 0));
        let mut collected = String::new();
        let mut seen: HashSet<String> = HashSet::new();
        let mut visited = 0usize;
        while let Some((element, depth)) = queue.pop_front() {
            if visited >= MAX_NODES || collected.len() >= MAX_BYTES {
                break;
            }
            visited += 1;

            if let Ok(pattern) =
                element.GetCurrentPatternAs::<IUIAutomationTextPattern>(UIA_TextPatternId)
                && let Ok(range) = pattern.DocumentRange()
                && let Ok(text) = range.GetText(4000)
            {
                append_text(&mut collected, &mut seen, &String::from_utf16_lossy(&text));
            }
            if let Ok(pattern) =
                element.GetCurrentPatternAs::<IUIAutomationValuePattern>(UIA_ValuePatternId)
                && let Ok(value) = pattern.CurrentValue()
            {
                append_text(&mut collected, &mut seen, &String::from_utf16_lossy(&value));
            }
            if let Ok(name) = element.CurrentName() {
                append_text(&mut collected, &mut seen, &String::from_utf16_lossy(&name));
            }

            if depth < MAX_DEPTH
                && visited + queue.len() < MAX_NODES
                && let Ok(mut child) = walker.GetFirstChildElement(&element)
            {
                while visited + queue.len() < MAX_NODES {
                    let next = walker.GetNextSiblingElement(&child).ok();
                    queue.push_back((child, depth + 1));
                    match next {
                        Some(next) => child = next,
                        None => break,
                    }
                }
            }
        }
        if collected.len() < 4 {
            return Err("UIA returned insufficient text".to_owned());
        }
        Ok(collected)
    }
}

/// Restores the COM apartment when this call initialized it.
struct ComGuard(bool);

impl Drop for ComGuard {
    fn drop(&mut self) {
        if self.0 {
            unsafe { CoUninitialize() };
        }
    }
}

fn append_text(collected: &mut String, seen: &mut HashSet<String>, text: &str) {
    let text = text.trim_matches(|character| matches!(character, ' ' | '\t' | '\r' | '\n'));
    if text.is_empty() || !seen.insert(text.to_owned()) {
        return;
    }
    if !collected.is_empty() {
        collected.push('\n');
    }
    if collected.len() + text.len() > MAX_BYTES {
        let mut end = (MAX_BYTES - collected.len()).min(text.len());
        while end > 0 && !text.is_char_boundary(end) {
            end -= 1;
        }
        collected.push_str(&text[..end]);
    } else {
        collected.push_str(text);
    }
}

#[cfg(test)]
mod uia_tests {
    use super::read_context_window_text;

    #[test]
    fn reads_text_from_the_foreground_window_when_available() {
        match read_context_window_text() {
            Ok(text) => {
                assert!(!text.is_empty());
                println!("UIA text bytes: {}", text.len());
            }
            Err(error) => eprintln!("skipping UIA live read: {error}"),
        }
    }
}
