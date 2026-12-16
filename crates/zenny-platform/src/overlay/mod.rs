//! Native no-focus status overlay shown while recording, recognizing or
//! revising text.
//!
//! Ported from `voice_overlay.cpp` / `windows/voice_overlay.cpp`. The overlay
//! must never steal focus, so the Windows implementation is a layered,
//! topmost, tool window with `WS_EX_NOACTIVATE` that answers
//! `WM_MOUSEACTIVATE` with `MA_NOACTIVATE`.

#[cfg(target_os = "windows")]
mod windows;
#[cfg(target_os = "windows")]
pub use windows::VoiceOverlay;

#[cfg(not(target_os = "windows"))]
mod unsupported;
#[cfg(not(target_os = "windows"))]
pub use unsupported::VoiceOverlay;

/// What the overlay displays.
#[derive(Debug, Clone, Default, PartialEq)]
pub struct OverlayContent {
    pub title: String,
    pub detail: String,
    /// Draws the activity indicator and keeps it blinking.
    pub busy: bool,
    pub opacity: f64,
}

impl OverlayContent {
    /// A content value with the C++-style opacity default (0.85).
    pub fn new(title: impl Into<String>, detail: impl Into<String>, busy: bool) -> Self {
        Self {
            title: title.into(),
            detail: detail.into(),
            busy,
            opacity: 0.85,
        }
    }
}
