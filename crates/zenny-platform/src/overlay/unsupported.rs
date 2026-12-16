//! Placeholder for platforms whose native overlay is not ported yet.

use super::OverlayContent;

/// Overlay handle.
pub struct VoiceOverlay;

impl VoiceOverlay {
    pub fn new() -> Result<Self, String> {
        Err("the native overlay is not supported on this platform yet".to_owned())
    }

    pub fn show(&self, _content: OverlayContent) {}

    pub fn hide_after(&self, _milliseconds: i32) {}

    pub fn hide(&self) {}
}
