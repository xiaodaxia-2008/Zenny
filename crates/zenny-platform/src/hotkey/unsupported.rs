//! Placeholder for platforms whose hotkey layer is not ported yet.

/// A registered global shortcut.
pub struct HotkeyListener;

impl HotkeyListener {
    pub fn register(
        _shortcut: &str,
        _callback: impl Fn() + Send + 'static,
    ) -> Result<Self, String> {
        Err("global hotkeys are not supported on this platform yet".to_owned())
    }

    /// No-op: this platform has no hotkey implementation yet.
    pub fn simulate_press(&self) {}
}

/// Parses a shortcut string.
pub fn parse_shortcut(_shortcut: &str) -> Result<(u32, u32), String> {
    Err("global hotkeys are not supported on this platform yet".to_owned())
}
