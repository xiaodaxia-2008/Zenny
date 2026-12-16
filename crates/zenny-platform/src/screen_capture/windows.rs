//! Windows screen capture through GDI `BitBlt`.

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
mod tests {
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
