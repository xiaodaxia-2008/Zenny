//! Windows no-focus layered overlay.

use std::cell::RefCell;
use std::sync::atomic::{AtomicUsize, Ordering};
use std::sync::{Arc, Mutex, mpsc};
use std::thread::JoinHandle;

use windows_sys::Win32::Foundation::{COLORREF, HWND, LPARAM, LRESULT, POINT, RECT, SIZE, WPARAM};
use windows_sys::Win32::Graphics::Gdi::{
    BeginPaint, BitBlt, CLEARTYPE_QUALITY, CLIP_DEFAULT_PRECIS, CreateCompatibleBitmap,
    CreateCompatibleDC, CreateFontW, CreatePen, CreateRoundRectRgn, CreateSolidBrush,
    DEFAULT_CHARSET, DEFAULT_PITCH, DT_CALCRECT, DT_LEFT, DT_NOPREFIX, DT_RIGHT, DT_SINGLELINE,
    DT_VCENTER, DeleteDC, DeleteObject, DrawTextW, Ellipse, EndPaint, FF_DONTCARE, FW_NORMAL,
    FillRect, GetMonitorInfoW, GetStockObject, GetTextExtentPoint32W, HDC,
    MONITOR_DEFAULTTONEAREST, MONITORINFO, MonitorFromPoint, NULL_BRUSH, OUT_DEFAULT_PRECIS,
    PAINTSTRUCT, PS_SOLID, RoundRect, SRCCOPY, SelectObject, SetBkMode, SetTextColor, SetWindowRgn,
    TRANSPARENT,
};
use windows_sys::Win32::System::LibraryLoader::GetModuleHandleW;
use windows_sys::Win32::UI::HiDpi::GetDpiForWindow;
use windows_sys::Win32::UI::WindowsAndMessaging::{
    CreateWindowExW, DefWindowProcW, DestroyWindow, DispatchMessageW, GetClientRect, GetCursorPos,
    GetMessageW, GetSystemMetrics, HWND_TOPMOST, IDC_ARROW, IsWindowVisible, KillTimer, LWA_ALPHA,
    LoadCursorW, MA_NOACTIVATE, MSG, PostMessageW, PostQuitMessage, RegisterClassExW, SM_CXSCREEN,
    SM_CYSCREEN, SW_HIDE, SW_SHOWNOACTIVATE, SWP_NOACTIVATE, SWP_NOSIZE, SWP_SHOWWINDOW,
    SetLayeredWindowAttributes, SetTimer, SetWindowPos, ShowWindow, TranslateMessage, WM_APP,
    WM_CLOSE, WM_DESTROY, WM_ERASEBKGND, WM_MOUSEACTIVATE, WM_PAINT, WM_TIMER, WNDCLASSEXW,
    WS_EX_LAYERED, WS_EX_NOACTIVATE, WS_EX_TOOLWINDOW, WS_EX_TOPMOST, WS_POPUP,
};

use super::OverlayContent;

const UPDATE: u32 = WM_APP + 1;
const HIDE_AFTER: u32 = WM_APP + 2;
const HIDE: u32 = WM_APP + 3;
const BLINK_TIMER: usize = 1;
const HIDE_TIMER: usize = 2;
const BLINK_INTERVAL_MS: u32 = 50;
const BASE_WIDTH: i32 = 340;
const BASE_HEIGHT: i32 = 64;
const BASE_RADIUS: i32 = 14;
const BASE_BOTTOM_MARGIN: i32 = 32;

thread_local! {
    static STATE: RefCell<Option<WindowState>> = const { RefCell::new(None) };
}

struct WindowState {
    pending: Arc<Mutex<OverlayContent>>,
    content: OverlayContent,
    dpi: u32,
    blink_active: bool,
    blink_tick: u32,
}

/// Handle to the overlay thread. Dropping it closes the window.
pub struct VoiceOverlay {
    pending: Arc<Mutex<OverlayContent>>,
    hwnd: Arc<AtomicUsize>,
    thread: Option<JoinHandle<()>>,
}

impl VoiceOverlay {
    /// Creates the hidden overlay window (nothing is shown until [`Self::show`]).
    pub fn new() -> Result<Self, String> {
        let pending = Arc::new(Mutex::new(OverlayContent::default()));
        let hwnd = Arc::new(AtomicUsize::new(0));
        let (ready_tx, ready_rx) = mpsc::channel();
        let thread_pending = Arc::clone(&pending);
        let thread_hwnd = Arc::clone(&hwnd);
        let thread = std::thread::spawn(move || run_loop(thread_pending, thread_hwnd, ready_tx));
        match ready_rx.recv() {
            Ok(Ok(())) => Ok(Self {
                pending,
                hwnd,
                thread: Some(thread),
            }),
            Ok(Err(error)) => {
                let _ = thread.join();
                Err(error)
            }
            Err(_) => Err("overlay thread failed".to_owned()),
        }
    }

    /// Shows `content`, or updates it when already visible.
    pub fn show(&self, content: OverlayContent) {
        if let Ok(mut pending) = self.pending.lock() {
            *pending = content;
        }
        post(self.hwnd.load(Ordering::SeqCst), UPDATE, 0, 0);
    }

    /// Hides the overlay after `milliseconds`, replacing a pending timer.
    pub fn hide_after(&self, milliseconds: i32) {
        post(
            self.hwnd.load(Ordering::SeqCst),
            HIDE_AFTER,
            milliseconds.max(0) as usize,
            0,
        );
    }

    pub fn hide(&self) {
        post(self.hwnd.load(Ordering::SeqCst), HIDE, 0, 0);
    }
}

impl Drop for VoiceOverlay {
    fn drop(&mut self) {
        let hwnd = self.hwnd.load(Ordering::SeqCst);
        if hwnd != 0 {
            unsafe {
                PostMessageW(hwnd as HWND, WM_CLOSE, 0, 0);
            }
        }
        if let Some(thread) = self.thread.take() {
            let _ = thread.join();
        }
    }
}

fn post(hwnd: usize, message: u32, wparam: usize, lparam: isize) {
    if hwnd != 0 {
        unsafe {
            PostMessageW(hwnd as HWND, message, wparam, lparam);
        }
    }
}

fn run_loop(
    pending: Arc<Mutex<OverlayContent>>,
    hwnd_slot: Arc<AtomicUsize>,
    ready: mpsc::Sender<Result<(), String>>,
) {
    unsafe {
        let instance = GetModuleHandleW(std::ptr::null());
        let class_name = wide("ZennyNativeVoiceOverlayClass");
        let window_name = wide("Zenny Overlay");
        let mut class: WNDCLASSEXW = std::mem::zeroed();
        class.cbSize = size_of::<WNDCLASSEXW>() as u32;
        class.lpfnWndProc = Some(window_proc);
        class.hInstance = instance;
        class.hCursor = LoadCursorW(std::ptr::null_mut(), IDC_ARROW);
        class.lpszClassName = class_name.as_ptr();
        RegisterClassExW(&class);
        STATE.with(|state| {
            *state.borrow_mut() = Some(WindowState {
                pending,
                content: OverlayContent::default(),
                dpi: 96,
                blink_active: false,
                blink_tick: 0,
            });
        });
        let hwnd = CreateWindowExW(
            WS_EX_LAYERED | WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
            class_name.as_ptr(),
            window_name.as_ptr(),
            WS_POPUP,
            0,
            0,
            BASE_WIDTH,
            BASE_HEIGHT,
            std::ptr::null_mut(),
            std::ptr::null_mut(),
            instance,
            std::ptr::null_mut(),
        );
        if hwnd.is_null() {
            let _ = ready.send(Err("cannot create overlay window".to_owned()));
            return;
        }
        hwnd_slot.store(hwnd as usize, Ordering::SeqCst);
        let _ = ready.send(Ok(()));
        let mut message: MSG = std::mem::zeroed();
        while GetMessageW(&mut message, std::ptr::null_mut(), 0, 0) > 0 {
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
        hwnd_slot.store(0, Ordering::SeqCst);
    }
}

unsafe extern "system" fn window_proc(
    hwnd: HWND,
    message: u32,
    wparam: WPARAM,
    lparam: LPARAM,
) -> LRESULT {
    // WM_DESTROY can arrive re-entrantly (DestroyWindow from WM_CLOSE), when
    // the state below is already taken, so the quit is handled first.
    if message == WM_DESTROY {
        unsafe { PostQuitMessage(0) };
        return unsafe { DefWindowProcW(hwnd, message, wparam, lparam) };
    }
    // Take the state out while handling the message: Win32 calls inside the
    // handler can dispatch further messages synchronously, and those must not
    // re-enter a borrowed state (they get the default procedure instead).
    let state = STATE.with(|cell| cell.borrow_mut().take());
    match state {
        Some(mut state) => {
            let result = handle_message(hwnd, message, wparam, lparam, &mut state);
            STATE.with(|cell| *cell.borrow_mut() = Some(state));
            result
        }
        None => unsafe { DefWindowProcW(hwnd, message, wparam, lparam) },
    }
}

fn handle_message(
    hwnd: HWND,
    message: u32,
    wparam: WPARAM,
    lparam: LPARAM,
    state: &mut WindowState,
) -> LRESULT {
    unsafe {
        match message {
            WM_MOUSEACTIVATE => MA_NOACTIVATE as LRESULT,
            WM_ERASEBKGND => 1,
            UPDATE => {
                KillTimer(hwnd, HIDE_TIMER);
                if let Ok(pending) = state.pending.lock() {
                    state.content = pending.clone();
                }
                let opacity = state.content.opacity.clamp(0.15, 1.0);
                SetLayeredWindowAttributes(hwnd, 0, (opacity * 255.0) as u8, LWA_ALPHA);
                if state.content.busy {
                    if !state.blink_active {
                        state.blink_active = true;
                        state.blink_tick = 0;
                        SetTimer(hwnd, BLINK_TIMER, BLINK_INTERVAL_MS, None);
                    }
                } else {
                    state.blink_active = false;
                    KillTimer(hwnd, BLINK_TIMER);
                }
                if IsWindowVisible(hwnd) == 0 {
                    position_and_resize(hwnd, state);
                    ShowWindow(hwnd, SW_SHOWNOACTIVATE);
                }
                windows_sys::Win32::Graphics::Gdi::InvalidateRect(hwnd, std::ptr::null(), 0);
                0
            }
            HIDE_AFTER => {
                let delay = wparam as u32;
                KillTimer(hwnd, HIDE_TIMER);
                if delay == 0 {
                    state.blink_active = false;
                    KillTimer(hwnd, BLINK_TIMER);
                    ShowWindow(hwnd, SW_HIDE);
                } else {
                    SetTimer(hwnd, HIDE_TIMER, delay, None);
                }
                0
            }
            HIDE => {
                KillTimer(hwnd, HIDE_TIMER);
                KillTimer(hwnd, BLINK_TIMER);
                state.blink_active = false;
                ShowWindow(hwnd, SW_HIDE);
                0
            }
            WM_TIMER => {
                if wparam == BLINK_TIMER {
                    state.blink_tick = state.blink_tick.wrapping_add(1);
                    windows_sys::Win32::Graphics::Gdi::InvalidateRect(hwnd, std::ptr::null(), 0);
                } else if wparam == HIDE_TIMER {
                    KillTimer(hwnd, HIDE_TIMER);
                    KillTimer(hwnd, BLINK_TIMER);
                    state.blink_active = false;
                    ShowWindow(hwnd, SW_HIDE);
                }
                0
            }
            WM_PAINT => {
                let mut paint: PAINTSTRUCT = std::mem::zeroed();
                let hdc = BeginPaint(hwnd, &mut paint);
                paint_window(hwnd, hdc, state);
                EndPaint(hwnd, &paint);
                0
            }
            WM_CLOSE => {
                KillTimer(hwnd, HIDE_TIMER);
                KillTimer(hwnd, BLINK_TIMER);
                DestroyWindow(hwnd);
                0
            }
            _ => DefWindowProcW(hwnd, message, wparam, lparam),
        }
    }
}

fn position_and_resize(hwnd: HWND, state: &mut WindowState) {
    unsafe {
        let mut cursor = POINT { x: 0, y: 0 };
        GetCursorPos(&mut cursor);
        let monitor = MonitorFromPoint(cursor, MONITOR_DEFAULTTONEAREST);
        let mut info: MONITORINFO = std::mem::zeroed();
        info.cbSize = size_of::<MONITORINFO>() as u32;
        let mut work = RECT {
            left: 0,
            top: 0,
            right: GetSystemMetrics(SM_CXSCREEN),
            bottom: GetSystemMetrics(SM_CYSCREEN),
        };
        if GetMonitorInfoW(monitor, &mut info) != 0 {
            work = info.rcWork;
        }
        // Move to the target monitor before querying DPI so it reflects the
        // destination display rather than the previous one.
        SetWindowPos(
            hwnd,
            HWND_TOPMOST,
            work.left,
            work.top,
            0,
            0,
            SWP_NOSIZE | SWP_NOACTIVATE,
        );
        let dpi = GetDpiForWindow(hwnd);
        state.dpi = if dpi == 0 { 96 } else { dpi };
        let width = scale_for_dpi(BASE_WIDTH, state.dpi);
        let height = scale_for_dpi(BASE_HEIGHT, state.dpi);
        let margin = scale_for_dpi(BASE_BOTTOM_MARGIN, state.dpi);
        let radius = scale_for_dpi(BASE_RADIUS, state.dpi);
        let x = (work.left + ((work.right - work.left) - width) / 2).max(work.left + 8);
        let y = (work.bottom - height - margin).max(work.top + 8);
        SetWindowPos(
            hwnd,
            HWND_TOPMOST,
            x,
            y,
            width,
            height,
            SWP_NOACTIVATE | SWP_SHOWWINDOW,
        );
        let region = CreateRoundRectRgn(0, 0, width + 1, height + 1, radius, radius);
        SetWindowRgn(hwnd, region, 1);
    }
}

fn paint_window(hwnd: HWND, hdc: HDC, state: &WindowState) {
    unsafe {
        let mut rect = RECT::default();
        GetClientRect(hwnd, &mut rect);
        let width = rect.right - rect.left;
        let height = rect.bottom - rect.top;
        if width <= 0 || height <= 0 {
            return;
        }
        let memory = CreateCompatibleDC(hdc);
        let bitmap = CreateCompatibleBitmap(hdc, width, height);
        let old_bitmap = SelectObject(memory, bitmap);

        let background = CreateSolidBrush(rgb(45, 45, 48));
        FillRect(memory, &rect, background);
        DeleteObject(background);

        let radius = scale_for_dpi(BASE_RADIUS, state.dpi);
        let border = CreatePen(PS_SOLID, 1, rgb(82, 82, 88));
        let old_pen = SelectObject(memory, border);
        let old_brush = SelectObject(memory, GetStockObject(NULL_BRUSH));
        RoundRect(memory, 0, 0, width, height, radius, radius);
        SelectObject(memory, old_brush);
        SelectObject(memory, old_pen);
        DeleteObject(border);

        SetBkMode(memory, TRANSPARENT as i32);

        let pad_x = scale_for_dpi(14, state.dpi);
        let max_title_width = scale_for_dpi(74, state.dpi);
        let dot_size = scale_for_dpi(8, state.dpi);

        // Pulse indicator dot while busy.
        let mut pulse = 1.0f64;
        if state.content.busy {
            let phase = f64::from(state.blink_tick % 24) / 24.0 * std::f64::consts::TAU;
            pulse = 0.25 + 0.75 * (0.5 - 0.5 * phase.cos());
        }
        let (dot_r, dot_g, dot_b) = if state.content.busy {
            (
                (90.0 + 150.0 * pulse) as u8,
                (180.0 + 60.0 * pulse) as u8,
                (120.0 + 135.0 * pulse) as u8,
            )
        } else {
            (96, 200, 140)
        };
        let dot_brush = CreateSolidBrush(rgb(dot_r, dot_g, dot_b));
        let dot_pen = CreatePen(PS_SOLID, 1, rgb(dot_r, dot_g, dot_b));
        let old_brush = SelectObject(memory, dot_brush);
        let old_pen = SelectObject(memory, dot_pen);
        let dot_y = (height - dot_size) / 2;
        Ellipse(memory, pad_x, dot_y, pad_x + dot_size, dot_y + dot_size);
        SelectObject(memory, old_brush);
        SelectObject(memory, old_pen);
        DeleteObject(dot_brush);
        DeleteObject(dot_pen);

        let title_left = pad_x + dot_size + scale_for_dpi(8, state.dpi);
        let mut title_width = 0;
        let title: Vec<u16> = state.content.title.encode_utf16().collect();
        if !title.is_empty() {
            let title_font = create_font(-scale_for_dpi(18, state.dpi), "Segoe UI Emoji");
            let old_font = SelectObject(memory, title_font);
            let mut calc = RECT {
                left: 0,
                top: 0,
                right: max_title_width,
                bottom: height,
            };
            DrawTextW(
                memory,
                title.as_ptr(),
                title.len() as i32,
                &mut calc,
                DT_CALCRECT | DT_SINGLELINE | DT_NOPREFIX,
            );
            title_width =
                max_title_width.min((calc.right - calc.left) + scale_for_dpi(8, state.dpi));
            let alpha = if state.content.busy {
                (110.0 + 130.0 * pulse) as u8
            } else {
                230
            };
            SetTextColor(memory, rgb(alpha, alpha, alpha));
            let mut title_rect = RECT {
                left: title_left,
                top: 0,
                right: title_left + title_width,
                bottom: height,
            };
            DrawTextW(
                memory,
                title.as_ptr(),
                title.len() as i32,
                &mut title_rect,
                DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX,
            );
            SelectObject(memory, old_font);
            DeleteObject(title_font);
        }

        let detail_left = title_left + title_width;
        let detail: Vec<u16> = state.content.detail.encode_utf16().collect();
        let detail_font = create_font(-scale_for_dpi(14, state.dpi), "Segoe UI");
        let old_font = SelectObject(memory, detail_font);
        SetTextColor(memory, rgb(232, 232, 236));
        let mut detail_rect = RECT {
            left: detail_left,
            top: 0,
            right: width - pad_x,
            bottom: height,
        };
        let mut text_size = SIZE { cx: 0, cy: 0 };
        GetTextExtentPoint32W(memory, detail.as_ptr(), detail.len() as i32, &mut text_size);
        let align = if text_size.cx > (detail_rect.right - detail_rect.left) {
            DT_RIGHT
        } else {
            DT_LEFT
        };
        DrawTextW(
            memory,
            detail.as_ptr(),
            detail.len() as i32,
            &mut detail_rect,
            align | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX,
        );
        SelectObject(memory, old_font);
        DeleteObject(detail_font);

        BitBlt(hdc, 0, 0, width, height, memory, 0, 0, SRCCOPY);
        SelectObject(memory, old_bitmap);
        DeleteObject(bitmap);
        DeleteDC(memory);
    }
}

unsafe fn create_font(height: i32, face: &str) -> windows_sys::Win32::Graphics::Gdi::HFONT {
    let face = wide(face);
    unsafe {
        CreateFontW(
            height,
            0,
            0,
            0,
            FW_NORMAL as i32,
            0,
            0,
            0,
            DEFAULT_CHARSET as u32,
            OUT_DEFAULT_PRECIS as u32,
            CLIP_DEFAULT_PRECIS as u32,
            CLEARTYPE_QUALITY as u32,
            (DEFAULT_PITCH | FF_DONTCARE) as u32,
            face.as_ptr(),
        )
    }
}

fn scale_for_dpi(value: i32, dpi: u32) -> i32 {
    value * dpi as i32 / 96
}

fn rgb(red: u8, green: u8, blue: u8) -> COLORREF {
    u32::from(red) | (u32::from(green) << 8) | (u32::from(blue) << 16)
}

fn wide(text: &str) -> Vec<u16> {
    text.encode_utf16().chain(std::iter::once(0)).collect()
}

#[cfg(test)]
mod tests {
    use super::{VoiceOverlay, scale_for_dpi};
    use crate::overlay::OverlayContent;

    #[test]
    fn scales_for_dpi() {
        assert_eq!(scale_for_dpi(340, 96), 340);
        assert_eq!(scale_for_dpi(340, 144), 510);
        assert_eq!(scale_for_dpi(14, 120), 17);
    }

    #[test]
    fn creates_and_drops_the_hidden_overlay() {
        let overlay = VoiceOverlay::new().expect("overlay window can be created");
        // Nothing is shown until show(), so the test does not flash a window.
        overlay.show(OverlayContent::new("🎙", "test", false));
        overlay.hide_after(0);
        overlay.hide();
        drop(overlay);
    }
}
