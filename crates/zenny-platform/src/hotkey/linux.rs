//! Linux global hotkeys through X11 `XGrabKey`.

use std::sync::Arc;
use std::sync::atomic::{AtomicBool, Ordering};
use std::thread::JoinHandle;
use std::time::Duration;

use x11rb::connection::Connection;
use x11rb::protocol::Event;
use x11rb::protocol::xproto::{ConnectionExt, GrabMode, ModMask};
use x11rb::rust_connection::RustConnection;

/// A registered global shortcut. Dropping it unregisters the shortcut.
pub struct HotkeyListener {
    stop: Arc<AtomicBool>,
    worker: Option<JoinHandle<()>>,
}

impl HotkeyListener {
    /// Parses and grabs `shortcut`, invoking `callback` on every press.
    pub fn register(shortcut: &str, callback: impl Fn() + Send + 'static) -> Result<Self, String> {
        let (modifiers, key) = parse_shortcut(shortcut)?;
        let stop = Arc::new(AtomicBool::new(false));
        let thread_stop = Arc::clone(&stop);
        let (ready_tx, ready_rx) = std::sync::mpsc::channel();
        let worker = std::thread::spawn(move || {
            let result = run(modifiers, &key, &thread_stop, callback, &ready_tx);
            if let Err(error) = result {
                let _ = ready_tx.send(Err(error));
            }
        });
        ready_rx
            .recv_timeout(std::time::Duration::from_secs(5))
            .map_err(|_| "hotkey thread did not respond".to_owned())??;
        Ok(Self {
            stop,
            worker: Some(worker),
        })
    }

    /// No-op on Linux: presses come from the X server.
    pub fn simulate_press(&self) {}
}

impl Drop for HotkeyListener {
    fn drop(&mut self) {
        self.stop.store(true, Ordering::SeqCst);
        if let Some(worker) = self.worker.take() {
            let _ = worker.join();
        }
    }
}

fn run(
    modifiers: u16,
    key: &str,
    stop: &AtomicBool,
    callback: impl Fn(),
    ready: &std::sync::mpsc::Sender<Result<(), String>>,
) -> Result<(), String> {
    let (connection, screen) = x11rb::connect(None).map_err(|error| error.to_string())?;
    let root = connection.setup().roots[screen].root;
    let keycode = keycode_for(&connection, key)?;
    // Grab the shortcut with every lock-state combination the X server may
    // report (CapsLock, NumLock, ScrollLock).
    let locks = [
        0u16,
        u16::from(ModMask::LOCK),
        u16::from(ModMask::M2),
        u16::from(ModMask::LOCK) | u16::from(ModMask::M2),
    ];
    for lock in locks {
        connection
            .grab_key(
                true,
                root,
                ModMask::from(modifiers | lock),
                keycode,
                GrabMode::ASYNC,
                GrabMode::ASYNC,
            )
            .map_err(|error| error.to_string())?
            .check()
            .map_err(|error| error.to_string())?;
    }
    connection.flush().map_err(|error| error.to_string())?;
    let _ = ready.send(Ok(()));
    while !stop.load(Ordering::SeqCst) {
        while let Some(event) = connection
            .poll_for_event()
            .map_err(|error| error.to_string())?
        {
            if matches!(event, Event::KeyPress(_)) {
                callback();
            }
        }
        std::thread::sleep(Duration::from_millis(20));
    }
    for lock in locks {
        let _ = connection.ungrab_key(keycode, root, ModMask::from(modifiers | lock));
    }
    let _ = connection.flush();
    Ok(())
}

/// Parses `Ctrl+Alt+Space` style shortcuts into an X11 modifier mask and a
/// keysym name.
pub fn parse_shortcut(shortcut: &str) -> Result<(u16, String), String> {
    if shortcut.trim().is_empty() {
        return Err("shortcut is empty".to_owned());
    }
    let mut modifiers = 0u16;
    let mut key = None;
    for part in shortcut.split('+') {
        let token = part.trim().to_ascii_lowercase();
        if token.is_empty() {
            return Err(format!("invalid shortcut: {shortcut}"));
        }
        match token.as_str() {
            "ctrl" | "control" => modifiers |= u16::from(ModMask::CONTROL),
            "alt" => modifiers |= u16::from(ModMask::M1),
            "shift" => modifiers |= u16::from(ModMask::SHIFT),
            "win" | "meta" | "super" => modifiers |= u16::from(ModMask::M4),
            _ => {
                if key.is_some() {
                    return Err(format!("invalid shortcut: {shortcut}"));
                }
                key = Some(token);
            }
        }
    }
    let key = key.ok_or_else(|| format!("shortcut has no key: {shortcut}"))?;
    Ok((modifiers, key))
}

/// X11 keysym for a lowercase key name.
fn keysym(name: &str) -> Result<u32, String> {
    if let Some(function) = name.strip_prefix('f')
        && let Ok(index) = function.parse::<u32>()
        && (1..=12).contains(&index)
    {
        return Ok(0xffbe + index - 1);
    }
    let named = match name {
        "space" => 0x0020,
        "enter" | "return" => 0xff0d,
        "tab" => 0xff09,
        "escape" | "esc" => 0xff1b,
        "backspace" => 0xff08,
        "delete" | "del" => 0xffff,
        "home" => 0xff50,
        "end" => 0xff57,
        "left" => 0xff51,
        "up" => 0xff52,
        "right" => 0xff53,
        "down" => 0xff54,
        _ => 0,
    };
    if named != 0 {
        return Ok(named);
    }
    let mut characters = name.chars();
    match (characters.next(), characters.next()) {
        (Some(character), None) if character.is_ascii_alphanumeric() => {
            Ok(character.to_ascii_uppercase() as u32)
        }
        _ => Err(format!("unsupported key: {name}")),
    }
}

fn keycode_for(connection: &RustConnection, name: &str) -> Result<u8, String> {
    let wanted = keysym(name)?;
    let setup = connection.setup();
    let minimum = setup.min_keycode;
    let count = setup.max_keycode - minimum + 1;
    let mapping = connection
        .get_keyboard_mapping(minimum, count)
        .map_err(|error| error.to_string())?
        .reply()
        .map_err(|error| error.to_string())?;
    let per_keycode = mapping.keysyms_per_keycode as usize;
    for (index, symbols) in mapping.keysyms.chunks(per_keycode).enumerate() {
        if symbols.contains(&wanted) {
            return Ok(minimum + index as u8);
        }
    }
    Err(format!("no keycode for key: {name}"))
}

#[cfg(test)]
mod tests {
    use super::parse_shortcut;

    #[test]
    fn parses_and_rejects_shortcuts() {
        assert_eq!(parse_shortcut("Ctrl+Alt+Space").unwrap().1, "space");
        assert_eq!(parse_shortcut("Space").unwrap().0, 0);
        assert!(parse_shortcut("Hyper+Space").is_err());
        assert!(parse_shortcut("Ctrl+").is_err());
        assert!(parse_shortcut("").is_err());
        assert!(parse_shortcut("Ctrl+Alt").is_err());
        assert!(parse_shortcut("Ctrl+A+B").is_err());
    }


    #[test]
    #[ignore = "X11 grab hangs under Xvfb; needs a real display"]
    fn grabs_a_key_when_a_display_is_available() {
        if std::env::var_os("DISPLAY").is_none() {
            eprintln!("skipping: no X11 display");
            return;
        }
        let listener =
            super::HotkeyListener::register("Ctrl+Alt+K", || {}).expect("Ctrl+Alt+K registers");
        drop(listener);
    }
}



