//! Linux global hotkeys through X11 `XGrabKey`.

use std::sync::Arc;
use std::sync::atomic::{AtomicBool, Ordering};
use std::thread::JoinHandle;
use std::time::Duration;

use x11rb::connection::Connection;
use x11rb::protocol::Event;
use x11rb::protocol::xproto::{ConnectionExt, GrabMode, ModMask};
use x11rb::rust_connection::{DefaultStream, RustConnection};

/// A registered global shortcut. Dropping it unregisters the shortcut.
pub struct HotkeyListener {
    stop: Arc<AtomicBool>,
    worker: Option<JoinHandle<()>>,
    /// Whether dropping waits for the worker (X11) or detaches it (portal,
    /// whose blocking signal read cannot be interrupted).
    join_on_drop: bool,
}

impl HotkeyListener {
    /// Parses and grabs `shortcut`, invoking `callback` on every press.
    pub fn register(shortcut: &str, callback: impl Fn() + Send + 'static) -> Result<Self, String> {
        let backend = select_backend(
            std::env::var("XDG_SESSION_TYPE").ok().as_deref(),
            std::env::var("WAYLAND_DISPLAY").ok().as_deref(),
            std::env::var("XDG_CURRENT_DESKTOP").ok().as_deref(),
        );
        // The portal owns shortcuts on Wayland. Under XWayland we keep the X11
        // grab (it works today in WSLg); preferring the portal there needs a
        // fallback that can reclaim the callback, which is not implemented.
        if backend != HotkeyBackend::X11 && std::env::var_os("DISPLAY").is_none() {
            return register_portal(shortcut, callback);
        }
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
            join_on_drop: true,
        })
    }

    /// No-op on Linux: presses come from the X server.
    pub fn simulate_press(&self) {}
}

impl Drop for HotkeyListener {
    fn drop(&mut self) {
        self.stop.store(true, Ordering::SeqCst);
        if let Some(worker) = self.worker.take()
            && self.join_on_drop
        {
            let _ = worker.join();
        }
    }
}

/// Registers a shortcut through the desktop portal. The activation loop runs
/// on a detached thread: the blocking signal read cannot be interrupted, so
/// dropping the listener only sets the stop flag.
fn register_portal(
    shortcut: &str,
    callback: impl Fn() + Send + 'static,
) -> Result<HotkeyListener, String> {
    let trigger = portal_trigger(shortcut);
    if trigger.is_empty() {
        return Err(format!("unsupported Wayland global shortcut: {shortcut}"));
    }
    let id = shortcut_id(&trigger);
    let mut manager = portal::Manager::default();
    manager.register(portal::Shortcut::new(&id, "", &trigger), move || callback())?;
    let mut transport = portal::ZbusTransport::connect()?;
    manager.commit(&mut transport)?;
    let session = manager
        .session()
        .ok_or_else(|| "Wayland portal did not return a shortcut session".to_owned())?
        .to_owned();
    let stop = Arc::new(AtomicBool::new(false));
    let thread_stop = Arc::clone(&stop);
    let worker = std::thread::spawn(move || {
        while !thread_stop.load(Ordering::SeqCst) {
            match transport.next_activation(&session) {
                Ok(id) => manager.activate(&session, &id),
                Err(_) => break,
            }
        }
    });
    Ok(HotkeyListener {
        stop,
        worker: Some(worker),
        join_on_drop: false,
    })
}

fn run(
    modifiers: u16,
    key: &str,
    stop: &AtomicBool,
    callback: impl Fn(),
    ready: &std::sync::mpsc::Sender<Result<(), String>>,
) -> Result<(), String> {
    let (connection, screen) = connect()?;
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

/// Connects to the X server through its abstract socket with X authority.
fn connect() -> Result<(RustConnection, usize), String> {
    let display = std::env::var("DISPLAY").map_err(|_| "DISPLAY is not set".to_owned())?;
    let number = display
        .rsplit(':')
        .next()
        .and_then(|part| part.split('.').next())
        .unwrap_or("0");
    use std::os::linux::net::SocketAddrExt;
    let mut last_error = String::new();
    let mut connected = None;
    for base in ["/tmp/.X11-unix", "/mnt/wslg/.X11-unix"] {
        let path = format!("{base}/X{number}");
        // Filesystem socket first, then the abstract namespace.
        if let Ok(stream) = std::os::unix::net::UnixStream::connect(&path) {
            connected = Some(stream);
            break;
        }
        if let Ok(address) = std::os::unix::net::SocketAddr::from_abstract_name(path.as_bytes())
            && let Ok(stream) = std::os::unix::net::UnixStream::connect_addr(&address)
        {
            connected = Some(stream);
            break;
        }
        last_error = format!("cannot connect to {path}");
    }
    let stream = connected.ok_or(last_error)?;
    let (stream, _peer) =
        DefaultStream::from_unix_stream(stream).map_err(|error| error.to_string())?;
    // WSLg needs no authorization; Xvfb and desktops provide a cookie.
    let (auth_name, auth_data) = read_auth(number).unwrap_or_default();
    RustConnection::connect_to_stream_with_auth_info(stream, 0, auth_name, auth_data)
        .map_err(|error| error.to_string())
        .map(|connection| (connection, 0))
}

/// Reads the MIT-MAGIC-COOKIE-1 entry for `display_number` from XAUTHORITY.
fn read_auth(display_number: &str) -> Result<(Vec<u8>, Vec<u8>), String> {
    let path = std::env::var("XAUTHORITY")
        .map(std::path::PathBuf::from)
        .or_else(|_| {
            std::env::var("HOME").map(|home| std::path::PathBuf::from(home).join(".Xauthority"))
        })
        .map_err(|_| "XAUTHORITY is not set".to_owned())?;
    let data = std::fs::read(path).map_err(|error| error.to_string())?;
    let mut offset = 0;
    let read_field = |data: &[u8], offset: &mut usize| -> Option<Vec<u8>> {
        let length = data.get(*offset..*offset + 2)?;
        let length = usize::from(u16::from_be_bytes([length[0], length[1]]));
        *offset += 2;
        let field = data.get(*offset..*offset + length)?.to_vec();
        *offset += length;
        Some(field)
    };
    while offset < data.len() {
        let truncated = || "truncated X authority file".to_owned();
        let _family = data.get(offset..offset + 2).ok_or_else(truncated)?.to_vec();
        offset += 2;
        let _address = read_field(&data, &mut offset).ok_or_else(truncated)?;
        let entry_number = read_field(&data, &mut offset).ok_or_else(truncated)?;
        let name = read_field(&data, &mut offset).ok_or_else(truncated)?;
        let cookie = read_field(&data, &mut offset).ok_or_else(truncated)?;
        if name == b"MIT-MAGIC-COOKIE-1" && String::from_utf8_lossy(&entry_number) == display_number
        {
            return Ok((name, cookie));
        }
    }
    Err("no X authority entry found".to_owned())
}
/// Which Linux global-shortcut mechanism a session needs, mirroring
/// `createDesktopHotkey` in `src/core/linux/desktop_hotkey.cpp`.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum HotkeyBackend {
    X11,
    Portal,
    KdePortal,
}

/// Picks the backend from the session environment: a Wayland session uses the
/// desktop portal (KDE's own variant on KDE), everything else X11.
pub fn select_backend(
    session_type: Option<&str>,
    wayland_display: Option<&str>,
    current_desktop: Option<&str>,
) -> HotkeyBackend {
    let wayland = session_type == Some("wayland")
        || wayland_display.is_some_and(|display| !display.is_empty());
    if !wayland {
        return HotkeyBackend::X11;
    }
    if current_desktop.is_some_and(|desktop| desktop.to_ascii_uppercase().contains("KDE")) {
        HotkeyBackend::KdePortal
    } else {
        HotkeyBackend::Portal
    }
}

/// Converts a shortcut (`Ctrl+Alt+Space`) to the portal's trigger format
/// (`CTRL+ALT+space`), like `portalTrigger` in `portal_hotkey.cpp`. Returns an
/// empty string when a part is empty.
pub fn portal_trigger(shortcut: &str) -> String {
    let mut result = String::new();
    for part in shortcut.split('+') {
        let part: String = part.chars().filter(|character| !character.is_whitespace()).collect();
        let upper = part.to_ascii_uppercase();
        let mapped = match upper.as_str() {
            "CTRL" | "CONTROL" => "CTRL".to_owned(),
            "ALT" => "ALT".to_owned(),
            "SHIFT" => "SHIFT".to_owned(),
            "WIN" | "META" | "SUPER" => "LOGO".to_owned(),
            "SPACE" | "空格" => "space".to_owned(),
            "ENTER" | "RETURN" | "回车" => "Return".to_owned(),
            "ESC" | "ESCAPE" | "退出" => "Escape".to_owned(),
            "BACKSPACE" | "退格" => "BackSpace".to_owned(),
            _ if part.len() == 1 => part.to_ascii_lowercase(),
            _ => part.clone(),
        };
        if mapped.is_empty() {
            return String::new();
        }
        if !result.is_empty() {
            result.push('+');
        }
        result.push_str(&mapped);
    }
    result
}

/// Stable portal shortcut id (`zenny_ctrl_alt_space`) for a trigger, like
/// `shortcutId` in `portal_hotkey.cpp`.
pub fn shortcut_id(trigger: &str) -> String {
    let mut id = String::from("zenny_");
    for byte in trigger.bytes() {
        if byte.is_ascii_alphanumeric() {
            id.push((byte as char).to_ascii_lowercase());
        } else if !id.ends_with('_') {
            id.push('_');
        }
    }
    id
}

#[cfg(test)]
mod tests {
    use super::{HotkeyBackend, parse_shortcut, portal_trigger, select_backend, shortcut_id};

    #[test]
    fn selects_the_backend_like_the_cpp_version() {
        assert_eq!(select_backend(None, None, None), HotkeyBackend::X11);
        assert_eq!(
            select_backend(Some("x11"), None, Some("GNOME")),
            HotkeyBackend::X11
        );
        assert_eq!(
            select_backend(Some("wayland"), None, Some("GNOME")),
            HotkeyBackend::Portal
        );
        assert_eq!(
            select_backend(None, Some("wayland-0"), Some("KDE")),
            HotkeyBackend::KdePortal
        );
        assert_eq!(
            select_backend(Some("wayland"), None, Some("ubuntu:GNOME")),
            HotkeyBackend::Portal
        );
        // An empty WAYLAND_DISPLAY is not a Wayland session.
        assert_eq!(
            select_backend(None, Some(""), Some("KDE")),
            HotkeyBackend::X11
        );
    }

    #[test]
    fn converts_shortcuts_to_portal_triggers() {
        assert_eq!(portal_trigger("Ctrl+Alt+Space"), "CTRL+ALT+space");
        assert_eq!(portal_trigger("Control+Shift+A"), "CTRL+SHIFT+a");
        assert_eq!(portal_trigger("Super+Meta+Enter"), "LOGO+LOGO+Return");
        assert_eq!(portal_trigger("Ctrl+空格"), "CTRL+space");
        assert_eq!(portal_trigger("Alt+Esc"), "ALT+Escape");
        assert_eq!(portal_trigger("Ctrl+Backspace"), "CTRL+BackSpace");
        assert_eq!(portal_trigger("Ctrl++A"), "");
        assert_eq!(portal_trigger(""), "");
    }

    #[test]
    fn builds_stable_portal_ids() {
        assert_eq!(shortcut_id("CTRL+ALT+space"), "zenny_ctrl_alt_space");
        assert_eq!(shortcut_id("LOGO+Return"), "zenny_logo_return");
        assert_eq!(shortcut_id("CTRL--A"), "zenny_ctrl_a");
    }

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

/// The D-Bus pieces of the `org.freedesktop.portal.GlobalShortcuts` backend
/// that do not need a connection: request options and the payloads of the
/// `Response`/`Activated` signals. Ported from `portal_hotkey.cpp`; the zbus
/// transport that calls `CreateSession`/`BindShortcuts` is not written yet.
pub mod portal {
    // The zbus transport exists but is not wired into the listener yet.
    #![allow(dead_code)]

    use std::collections::HashMap;

    /// Application id registered with the host portal.
    pub const APP_ID: &str = "com.myshawn.zenny";

    /// Options for `CreateSession`.
    pub fn create_session_options(
        request_token: &str,
        session_token: &str,
    ) -> Vec<(&'static str, String)> {
        vec![
            ("handle_token", request_token.to_owned()),
            ("session_handle_token", session_token.to_owned()),
        ]
    }

    /// One entry of `BindShortcuts`.
    #[derive(Debug, Clone, PartialEq, Eq)]
    pub struct Shortcut {
        pub id: String,
        pub description: String,
        pub trigger: String,
    }

    impl Shortcut {
        /// Uses the default description when none is given.
        pub fn new(id: &str, description: &str, trigger: &str) -> Self {
            Self {
                id: id.to_owned(),
                description: if description.is_empty() {
                    "Activate Zenny voice input".to_owned()
                } else {
                    description.to_owned()
                },
                trigger: trigger.to_owned(),
            }
        }

        /// The `a{sv}` properties of the `(sa{sv})` tuple.
        pub fn properties(&self) -> Vec<(&'static str, String)> {
            vec![
                ("description", self.description.clone()),
                ("preferred_trigger", self.trigger.clone()),
            ]
        }
    }

    /// Meaning of a portal `Response` code.
    #[derive(Debug, Clone, Copy, PartialEq, Eq)]
    pub enum ResponseCode {
        Success,
        Denied,
        Failed,
    }

    pub fn response_code(code: u32) -> ResponseCode {
        match code {
            0 => ResponseCode::Success,
            1 => ResponseCode::Denied,
            _ => ResponseCode::Failed,
        }
    }

    /// The C++ error text for a failed request, or None on success:
    /// `Wayland <method> was denied (response 1): <details>`.
    pub fn response_error(method: &str, code: u32, details: Option<&str>) -> Option<String> {
        let verdict = match response_code(code) {
            ResponseCode::Success => return None,
            ResponseCode::Denied => "was denied",
            ResponseCode::Failed => "failed",
        };
        let mut message = format!("Wayland {method} {verdict} (response {code})");
        if let Some(details) = details {
            message.push_str(": ");
            message.push_str(details);
        }
        Some(message)
    }

    /// The session object path returned by `CreateSession` (`session_handle`
    /// arrives as `&o` or `&s`).
    pub fn session_handle(results: &HashMap<String, String>) -> Result<String, String> {
        let handle = results.get("session_handle").ok_or_else(|| {
            "Wayland portal did not return a shortcut session".to_owned()
        })?;
        if !handle.starts_with('/') {
            return Err("Wayland portal did not return a shortcut session".to_owned());
        }
        Ok(handle.clone())
    }

    /// `BindShortcuts` may answer "failed" while still having bound the
    /// shortcuts listed in its results; the C++ code accepts that case.
    pub fn bind_succeeded(code: u32, shortcut_count: usize) -> bool {
        code == 0 || (code == 2 && shortcut_count > 0)
    }

    /// The shortcut id an `Activated(session, id, timestamp, options)` signal
    /// fires, or None when it belongs to another session.
    pub fn activated<'a>(session: &str, current_session: &str, id: &'a str) -> Option<&'a str> {
        (session == current_session).then_some(id)
    }

    /// What the portal manager needs from a D-Bus connection. The zbus
    /// adapter is not written yet; tests use a mock.
    pub trait Transport {
        /// Calls `CreateSession` and returns the session object path once the
        /// portal answered the request.
        fn create_session(&mut self, options: &[(&'static str, String)]) -> Result<String, String>;
        /// Calls `BindShortcuts` for the session and returns how many were
        /// bound (the portal may bind fewer than requested).
        fn bind_shortcuts(
            &mut self,
            session: &str,
            shortcuts: &[Shortcut],
        ) -> Result<usize, String>;
    }

    /// Registered shortcuts plus the current portal session, like
    /// `PortalHotkeyManager` in `portal_hotkey.cpp`.
    #[derive(Default)]
    pub struct Manager {
        entries: Vec<Shortcut>,
        callbacks: std::collections::HashMap<String, Box<dyn FnMut() + Send>>,
        session: Option<String>,
        dirty: bool,
    }

    impl Manager {
        /// Adds a shortcut and its callback, rejecting a duplicate id.
        pub fn register(
            &mut self,
            shortcut: Shortcut,
            callback: impl FnMut() + Send + 'static,
        ) -> Result<(), String> {
            if self.entries.iter().any(|entry| entry.id == shortcut.id) {
                return Err("Wayland global shortcut is already registered".to_owned());
            }
            self.callbacks.insert(shortcut.id.clone(), Box::new(callback));
            self.entries.push(shortcut);
            self.dirty = true;
            Ok(())
        }

        /// Removes a shortcut; a following commit rebinds the session.
        pub fn unregister(&mut self, id: &str) {
            if self.entries.iter().position(|entry| entry.id == id).is_some() {
                self.entries.retain(|entry| entry.id != id);
                self.callbacks.remove(id);
                self.dirty = true;
            }
        }

        /// Rebinds the session when something changed: closes the old one and
        /// creates/binds a new one through the transport.
        pub fn commit(&mut self, transport: &mut impl Transport) -> Result<(), String> {
            if !self.dirty {
                return Ok(());
            }
            self.dirty = false;
            self.session = None;
            if self.entries.is_empty() {
                return Ok(());
            }
            let options = create_session_options("zenny_create_1", "zenny_session_1");
            let session = transport.create_session(&options)?;
            transport.bind_shortcuts(&session, &self.entries)?;
            self.session = Some(session);
            Ok(())
        }

        /// Dispatches an `Activated(session, id, ...)` signal.
        pub fn activate(&mut self, session: &str, id: &str) {
            let Some(current) = self.session.clone() else {
                return;
            };
            if let Some(id) = activated(session, &current, id)
                && let Some(callback) = self.callbacks.get_mut(id)
            {
                callback();
            }
        }

        pub fn session(&self) -> Option<&str> {
            self.session.as_deref()
        }

        pub fn entries(&self) -> &[Shortcut] {
            &self.entries
        }
    }

    /// zbus implementation of [`Transport`] on the session bus. The desktop
    /// portal owns the shortcut; this type performs the calls.
    pub struct ZbusTransport {
        connection: zbus::blocking::Connection,
    }

    impl ZbusTransport {
        pub fn connect() -> Result<Self, String> {
            zbus::blocking::Connection::session()
                .map(|connection| Self { connection })
                .map_err(|error| error.to_string())
        }

        fn proxy<'a>(
            &'a self,
            path: &str,
            interface: &'a str,
        ) -> Result<zbus::blocking::Proxy<'a>, String> {
            zbus::blocking::Proxy::new(
                &self.connection,
                "org.freedesktop.portal.Desktop",
                path.to_owned(),
                interface,
            )
            .map_err(|error| error.to_string())
        }

        /// Waits for the `Response` signal of a request and returns its code
        /// and results.
        fn response(
            &self,
            request: &str,
        ) -> Result<(u32, std::collections::HashMap<String, zbus::zvariant::OwnedValue>), String>
        {
            let proxy = self.proxy(request, "org.freedesktop.portal.Request")?;
            let messages = proxy
                .receive_signal("Response")
                .map_err(|error| error.to_string())?;
            for message in messages {
                return message
                    .body()
                    .deserialize()
                    .map_err(|error| error.to_string());
            }
            Err("desktop portal request timed out".to_owned())
        }

        /// Blocks until an `Activated` signal for `session` arrives and
        /// returns the shortcut id.
        pub fn next_activation(&self, session: &str) -> Result<String, String> {
            let proxy = self.proxy(
                "/org/freedesktop/portal/desktop",
                "org.freedesktop.portal.GlobalShortcuts",
            )?;
            let messages = proxy
                .receive_signal("Activated")
                .map_err(|error| error.to_string())?;
            for message in messages {
                let (activated_session, id, _timestamp, _options): (
                    zbus::zvariant::OwnedObjectPath,
                    String,
                    u64,
                    std::collections::HashMap<String, zbus::zvariant::OwnedValue>,
                ) = message
                    .body()
                    .deserialize()
                    .map_err(|error| error.to_string())?;
                if let Some(id) = activated(activated_session.as_str(), session, &id) {
                    return Ok(id.to_owned());
                }
            }
            Err("desktop portal shortcut stream ended".to_owned())
        }
    }

    fn string_value(value: zbus::zvariant::OwnedValue) -> Option<String> {
        let text: Result<String, _> = value.clone().try_into();
        if let Ok(text) = text {
            return Some(text);
        }
        let path: Result<zbus::zvariant::OwnedObjectPath, _> = value.try_into();
        path.ok().map(|path| path.to_string())
    }

    impl Transport for ZbusTransport {
        fn create_session(&mut self, options: &[(&'static str, String)]) -> Result<String, String> {
            let proxy = self.proxy(
                "/org/freedesktop/portal/desktop",
                "org.freedesktop.portal.GlobalShortcuts",
            )?;
            let mut map: std::collections::HashMap<&str, zbus::zvariant::Value> =
                std::collections::HashMap::new();
            for (key, value) in options {
                map.insert(key, zbus::zvariant::Value::from(value.clone()));
            }
            let request: zbus::zvariant::OwnedObjectPath = proxy
                .call("CreateSession", &(map,))
                .map_err(|error| error.to_string())?;
            let (code, results) = self.response(request.as_str())?;
            if let Some(error) = response_error("CreateSession", code, None) {
                return Err(error);
            }
            let results = results
                .into_iter()
                .filter_map(|(key, value)| string_value(value).map(|text| (key, text)))
                .collect();
            session_handle(&results)
        }

        fn bind_shortcuts(
            &mut self,
            session: &str,
            shortcuts: &[Shortcut],
        ) -> Result<usize, String> {
            let proxy = self.proxy(
                "/org/freedesktop/portal/desktop",
                "org.freedesktop.portal.GlobalShortcuts",
            )?;
            let entries: Vec<(
                String,
                std::collections::HashMap<&str, zbus::zvariant::Value>,
            )> = shortcuts
                .iter()
                .map(|shortcut| {
                    let properties = shortcut
                        .properties()
                        .into_iter()
                        .map(|(key, value)| (key, zbus::zvariant::Value::from(value)))
                        .collect();
                    (shortcut.id.clone(), properties)
                })
                .collect();
            let mut options: std::collections::HashMap<&str, zbus::zvariant::Value> =
                std::collections::HashMap::new();
            options.insert(
                "handle_token",
                zbus::zvariant::Value::from("zenny_bind_1"),
            );
            let request: zbus::zvariant::OwnedObjectPath = proxy
                .call("BindShortcuts", &(session, entries, "", options))
                .map_err(|error| error.to_string())?;
            let (code, results) = self.response(request.as_str())?;
            let bound = if results.contains_key("shortcuts") {
                shortcuts.len()
            } else {
                0
            };
            if !bind_succeeded(code, bound) {
                return Err(response_error("BindShortcuts", code, None)
                    .unwrap_or_else(|| "Wayland BindShortcuts failed".to_owned()));
            }
            Ok(bound)
        }
    }

    #[cfg(test)]
    mod tests {
        use super::*;

        #[test]
        fn builds_the_session_and_shortcut_payloads() {
            assert_eq!(
                create_session_options("zenny_create_1", "zenny_session_1"),
                vec![
                    ("handle_token", "zenny_create_1".to_owned()),
                    ("session_handle_token", "zenny_session_1".to_owned())
                ]
            );
            let shortcut = Shortcut::new("zenny_ctrl_alt_space", "", "CTRL+ALT+space");
            assert_eq!(shortcut.description, "Activate Zenny voice input");
            assert_eq!(
                shortcut.properties(),
                vec![
                    ("description", "Activate Zenny voice input".to_owned()),
                    ("preferred_trigger", "CTRL+ALT+space".to_owned())
                ]
            );
            assert_eq!(Shortcut::new("id", "Push to talk", "t").description, "Push to talk");
        }

        #[test]
        fn maps_response_codes_to_errors() {
            assert_eq!(response_code(0), ResponseCode::Success);
            assert_eq!(response_code(1), ResponseCode::Denied);
            assert_eq!(response_code(2), ResponseCode::Failed);
            assert_eq!(response_code(7), ResponseCode::Failed);
            assert_eq!(response_error("CreateSession", 0, None), None);
            assert_eq!(
                response_error("CreateSession", 1, Some("{'a': 1}")).unwrap(),
                "Wayland CreateSession was denied (response 1): {'a': 1}"
            );
            assert_eq!(
                response_error("BindShortcuts", 2, None).unwrap(),
                "Wayland BindShortcuts failed (response 2)"
            );
        }

        #[test]
        fn reads_the_session_and_accepts_partial_binds() {
            let mut results = HashMap::new();
            assert_eq!(
                session_handle(&results).unwrap_err(),
                "Wayland portal did not return a shortcut session"
            );
            results.insert("session_handle".to_owned(), "not-a-path".to_owned());
            assert!(session_handle(&results).is_err());
            results.insert(
                "session_handle".to_owned(),
                "/org/freedesktop/portal/desktop/session/1_1/zenny_session_1".to_owned(),
            );
            assert_eq!(
                session_handle(&results).unwrap(),
                "/org/freedesktop/portal/desktop/session/1_1/zenny_session_1"
            );
            assert!(bind_succeeded(0, 0));
            assert!(bind_succeeded(2, 1));
            assert!(!bind_succeeded(2, 0));
            assert!(!bind_succeeded(1, 3));
        }

        #[test]
        fn dispatches_only_the_current_sessions_activation() {
            let session = "/session/1";
            assert_eq!(activated(session, session, "zenny_ctrl_alt_space"), Some("zenny_ctrl_alt_space"));
            assert_eq!(activated("/session/2", session, "zenny_ctrl_alt_space"), None);
        }

        struct MockTransport {
            sessions: Vec<Vec<(&'static str, String)>>,
            binds: Vec<(String, Vec<String>)>,
            session: Result<String, String>,
        }

        impl Default for MockTransport {
            fn default() -> Self {
                Self {
                    sessions: Vec::new(),
                    binds: Vec::new(),
                    session: Ok("/session/1".to_owned()),
                }
            }
        }

        impl Transport for MockTransport {
            fn create_session(
                &mut self,
                options: &[(&'static str, String)],
            ) -> Result<String, String> {
                self.sessions.push(options.to_vec());
                self.session.clone()
            }

            fn bind_shortcuts(
                &mut self,
                session: &str,
                shortcuts: &[Shortcut],
            ) -> Result<usize, String> {
                self.binds.push((
                    session.to_owned(),
                    shortcuts.iter().map(|entry| entry.id.clone()).collect(),
                ));
                Ok(shortcuts.len())
            }
        }

        #[test]
        fn commits_once_and_dispatches_activations() {
            use std::sync::Arc;
            use std::sync::atomic::{AtomicUsize, Ordering};

            let mut manager = Manager::default();
            let hits = Arc::new(AtomicUsize::new(0));
            let counter = Arc::clone(&hits);
            manager
                .register(
                    Shortcut::new("zenny_ctrl_alt_space", "", "CTRL+ALT+space"),
                    move || {
                        counter.fetch_add(1, Ordering::SeqCst);
                    },
                )
                .unwrap();
            assert_eq!(
                manager
                    .register(Shortcut::new("zenny_ctrl_alt_space", "", "x"), || {})
                    .unwrap_err(),
                "Wayland global shortcut is already registered"
            );

            let mut transport = MockTransport {
                session: Ok("/session/1".to_owned()),
                ..Default::default()
            };
            manager.commit(&mut transport).unwrap();
            assert_eq!(manager.session(), Some("/session/1"));
            assert_eq!(transport.sessions.len(), 1);
            assert_eq!(
                transport.sessions[0],
                create_session_options("zenny_create_1", "zenny_session_1")
            );
            assert_eq!(transport.binds[0].0, "/session/1");
            assert_eq!(transport.binds[0].1, vec!["zenny_ctrl_alt_space"]);

            // Nothing changed: no new portal calls.
            manager.commit(&mut transport).unwrap();
            assert_eq!(transport.sessions.len(), 1);

            manager.activate("/other-session", "zenny_ctrl_alt_space");
            assert_eq!(hits.load(Ordering::SeqCst), 0);
            manager.activate("/session/1", "zenny_ctrl_alt_space");
            assert_eq!(hits.load(Ordering::SeqCst), 1);

            manager.unregister("zenny_ctrl_alt_space");
            manager.commit(&mut transport).unwrap();
            assert_eq!(manager.session(), None);
            assert_eq!(transport.sessions.len(), 1);
        }

        #[test]
        fn keeps_no_session_when_creation_fails() {
            let mut manager = Manager::default();
            manager
                .register(Shortcut::new("id", "", "CTRL+A"), || {})
                .unwrap();
            let mut transport = MockTransport {
                session: Err("no portal".to_owned()),
                ..Default::default()
            };
            assert_eq!(manager.commit(&mut transport).unwrap_err(), "no portal");
            assert_eq!(manager.session(), None);
            assert!(transport.binds.is_empty());
        }
    }
}

