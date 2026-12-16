//! Windows global hotkeys through `RegisterHotKey`.

use std::sync::mpsc;
use std::thread::JoinHandle;

use windows_sys::Win32::System::Threading::GetCurrentThreadId;
use windows_sys::Win32::UI::Input::KeyboardAndMouse::{
    MOD_ALT, MOD_CONTROL, MOD_NOREPEAT, MOD_SHIFT, MOD_WIN, RegisterHotKey, UnregisterHotKey,
    VK_BACK, VK_DELETE, VK_DOWN, VK_END, VK_ESCAPE, VK_F1, VK_HOME, VK_INSERT, VK_LEFT, VK_NEXT,
    VK_OEM_1, VK_OEM_2, VK_OEM_3, VK_OEM_4, VK_OEM_5, VK_OEM_6, VK_OEM_7, VK_OEM_COMMA,
    VK_OEM_MINUS, VK_OEM_PERIOD, VK_OEM_PLUS, VK_PRIOR, VK_RETURN, VK_RIGHT, VK_SPACE, VK_TAB,
    VK_UP,
};
use windows_sys::Win32::UI::WindowsAndMessaging::{
    GetMessageW, MSG, PostThreadMessageW, WM_APP, WM_HOTKEY,
};

const HOTKEY_ID: i32 = 1;
const WM_STOP: u32 = WM_APP + 1;

/// A registered global shortcut. Dropping it unregisters the shortcut.
pub struct HotkeyListener {
    thread_id: u32,
    worker: Option<JoinHandle<()>>,
}

impl HotkeyListener {
    /// Posts a synthetic `WM_HOTKEY` to the listener thread. Used by tests and
    /// by hosts that forward hotkey events.
    pub fn simulate_press(&self) {
        unsafe {
            PostThreadMessageW(self.thread_id, WM_HOTKEY, 0, 0);
        }
    }

    /// Parses and registers `shortcut`, invoking `callback` on every press.
    pub fn register(shortcut: &str, callback: impl Fn() + Send + 'static) -> Result<Self, String> {
        let (modifiers, key) = parse_shortcut(shortcut)?;
        let shortcut = shortcut.to_owned();
        let (ready_tx, ready_rx) = mpsc::channel();
        let worker = std::thread::spawn(move || unsafe {
            let thread_id = GetCurrentThreadId();
            if RegisterHotKey(
                std::ptr::null_mut(),
                HOTKEY_ID,
                modifiers | MOD_NOREPEAT,
                key,
            ) == 0
            {
                let _ = ready_tx.send(Err(format!("cannot register shortcut: {shortcut}")));
                return;
            }
            let _ = ready_tx.send(Ok(thread_id));
            let mut message: MSG = std::mem::zeroed();
            loop {
                let result = GetMessageW(&mut message, std::ptr::null_mut(), 0, 0);
                if result <= 0 {
                    break;
                }
                eprintln!("hotkey thread message: {}", message.message);
                if message.message == WM_HOTKEY {
                    callback();
                } else if message.message == WM_STOP {
                    break;
                }
            }
            UnregisterHotKey(std::ptr::null_mut(), HOTKEY_ID);
        });
        let thread_id = ready_rx
            .recv()
            .map_err(|_| "hotkey thread failed".to_owned())??;
        Ok(Self {
            thread_id,
            worker: Some(worker),
        })
    }
}

impl Drop for HotkeyListener {
    fn drop(&mut self) {
        unsafe {
            PostThreadMessageW(self.thread_id, WM_STOP, 0, 0);
        }
        if let Some(worker) = self.worker.take() {
            let _ = worker.join();
        }
    }
}

/// Parses `Ctrl+Alt+Space` style shortcuts into RegisterHotKey modifiers and
/// a virtual key.
pub fn parse_shortcut(shortcut: &str) -> Result<(u32, u32), String> {
    if shortcut.trim().is_empty() {
        return Err("shortcut is empty".to_owned());
    }
    let mut modifiers = 0u32;
    let mut key = None;
    for part in shortcut.split('+') {
        let token = part.trim().to_ascii_lowercase();
        if token.is_empty() {
            return Err(format!("invalid shortcut: {shortcut}"));
        }
        match token.as_str() {
            "ctrl" | "control" => modifiers |= MOD_CONTROL,
            "alt" => modifiers |= MOD_ALT,
            "shift" => modifiers |= MOD_SHIFT,
            "win" | "meta" | "super" => modifiers |= MOD_WIN,
            _ => {
                if key.is_some() {
                    return Err(format!("invalid shortcut: {shortcut}"));
                }
                key = Some(
                    virtual_key(&token)
                        .ok_or_else(|| format!("unsupported key in shortcut: {shortcut}"))?,
                );
            }
        }
    }
    let key = key.ok_or_else(|| format!("shortcut has no key: {shortcut}"))?;
    Ok((modifiers, key))
}

fn virtual_key(name: &str) -> Option<u32> {
    if let Some(function) = name.strip_prefix('f')
        && let Ok(index) = function.parse::<u32>()
        && (1..=24).contains(&index)
    {
        return Some(u32::from(VK_F1) + index - 1);
    }
    let named = match name {
        "space" => VK_SPACE,
        "enter" | "return" => VK_RETURN,
        "tab" => VK_TAB,
        "escape" | "esc" => VK_ESCAPE,
        "backspace" => VK_BACK,
        "delete" | "del" => VK_DELETE,
        "insert" | "ins" => VK_INSERT,
        "home" => VK_HOME,
        "end" => VK_END,
        "pageup" | "pgup" => VK_PRIOR,
        "pagedown" | "pgdn" => VK_NEXT,
        "up" => VK_UP,
        "down" => VK_DOWN,
        "left" => VK_LEFT,
        "right" => VK_RIGHT,
        ";" => VK_OEM_1,
        "/" => VK_OEM_2,
        "`" => VK_OEM_3,
        "[" => VK_OEM_4,
        "\\" => VK_OEM_5,
        "]" => VK_OEM_6,
        "'" => VK_OEM_7,
        "," => VK_OEM_COMMA,
        "-" => VK_OEM_MINUS,
        "." => VK_OEM_PERIOD,
        "=" => VK_OEM_PLUS,
        _ => 0,
    };
    if named != 0 {
        return Some(u32::from(named));
    }
    let mut characters = name.chars();
    match (characters.next(), characters.next()) {
        (Some(character), None) if character.is_ascii_alphanumeric() => {
            Some(u32::from(character.to_ascii_uppercase() as u16))
        }
        _ => None,
    }
}

#[cfg(test)]
mod tests {
    use std::sync::mpsc;
    use std::time::Duration;

    use super::{HotkeyListener, parse_shortcut};
    use windows_sys::Win32::UI::Input::KeyboardAndMouse::{
        INPUT, INPUT_KEYBOARD, KEYBDINPUT, KEYEVENTF_KEYUP, SendInput, VK_CONTROL, VK_MENU,
    };

    #[test]
    fn parses_and_rejects_shortcuts() {
        assert!(parse_shortcut("Ctrl+Alt+Space").is_ok());
        assert!(parse_shortcut("Ctrl+Shift+F12").is_ok());
        assert!(parse_shortcut("Space").is_ok());
        assert!(parse_shortcut("Hyper+Space").is_err());
        assert!(parse_shortcut("Ctrl+").is_err());
        assert!(parse_shortcut("").is_err());
        assert!(parse_shortcut("Ctrl+Alt").is_err());
        assert!(parse_shortcut("Ctrl+A+B").is_err());
    }

    #[test]
    fn delivers_posted_hotkey_messages() {
        let (sender, receiver) = mpsc::channel();
        let listener = HotkeyListener::register("Ctrl+Alt+K", move || {
            let _ = sender.send(());
        })
        .expect("Ctrl+Alt+K can be registered");
        listener.simulate_press();
        assert!(
            receiver.recv_timeout(Duration::from_secs(2)).is_ok(),
            "hotkey callback did not fire"
        );
        drop(listener);
    }

    #[test]
    fn rejects_a_duplicate_registration() {
        let first = HotkeyListener::register("Ctrl+Alt+J", || {}).expect("first registration");
        let error = HotkeyListener::register("Ctrl+Alt+J", || {})
            .map(|_| ())
            .unwrap_err();
        assert!(error.contains("cannot register shortcut"), "{error}");
        drop(first);
    }

    #[test]
    #[ignore = "SendInput needs a real interactive desktop"]
    fn receives_a_registered_hotkey() {
        let (sender, receiver) = mpsc::channel();
        let listener = HotkeyListener::register("Ctrl+Alt+K", move || {
            let _ = sender.send(());
        })
        .expect("Ctrl+Alt+K can be registered");
        send_key(VK_CONTROL, false);
        send_key(VK_MENU, false);
        send_key(u16::from(b'K'), false);
        send_key(u16::from(b'K'), true);
        send_key(VK_MENU, true);
        send_key(VK_CONTROL, true);
        assert!(
            receiver.recv_timeout(Duration::from_secs(2)).is_ok(),
            "hotkey callback did not fire"
        );
        drop(listener);
    }

    fn send_key(key: u16, up: bool) {
        let input = INPUT {
            r#type: INPUT_KEYBOARD,
            Anonymous: windows_sys::Win32::UI::Input::KeyboardAndMouse::INPUT_0 {
                ki: KEYBDINPUT {
                    wVk: key,
                    wScan: 0,
                    dwFlags: if up { KEYEVENTF_KEYUP } else { 0 },
                    time: 0,
                    dwExtraInfo: 0,
                },
            },
        };
        let sent = unsafe { SendInput(1, &input, size_of::<INPUT>() as i32) };
        assert_eq!(sent, 1, "SendInput failed");
    }
}
