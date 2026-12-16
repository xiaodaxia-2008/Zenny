//! Overlay sink shared by the HTTP workers and the hotkey worker.
//!
//! Wraps the native `VoiceOverlay` so the service can run without one
//! (headless tests, `--no-hotkey`) and so the recording flow can be tested
//! with a recording double.

use std::sync::Arc;

use zenny_platform::overlay::{OverlayContent, VoiceOverlay};

/// Destination for overlay updates.
pub trait OverlaySink: Send + Sync {
    fn show(&self, content: OverlayContent);
    fn hide_after(&self, milliseconds: i32);
}

impl OverlaySink for VoiceOverlay {
    fn show(&self, content: OverlayContent) {
        VoiceOverlay::show(self, content);
    }

    fn hide_after(&self, milliseconds: i32) {
        VoiceOverlay::hide_after(self, milliseconds);
    }
}

/// A shared handle to an optional overlay.
#[derive(Clone, Default)]
pub struct OverlayHandle {
    sink: Option<Arc<dyn OverlaySink>>,
}

impl OverlayHandle {
    /// No overlay (headless or disabled).
    pub fn disabled() -> Self {
        Self::default()
    }

    /// Uses `sink` for updates.
    pub fn new<S: OverlaySink + 'static>(sink: Arc<S>) -> Self {
        Self { sink: Some(sink) }
    }

    /// Shows (or updates) the overlay with default opacity.
    pub fn show(&self, title: &str, detail: &str, busy: bool) {
        if let Some(sink) = &self.sink {
            sink.show(OverlayContent {
                title: title.to_owned(),
                detail: detail.to_owned(),
                busy,
                opacity: 0.85,
            });
        }
    }

    /// Hides the overlay after a delay.
    pub fn hide_after(&self, milliseconds: i32) {
        if let Some(sink) = &self.sink {
            sink.hide_after(milliseconds);
        }
    }
}

#[cfg(test)]
mod tests {
    use std::sync::{Arc, Mutex};

    use zenny_platform::overlay::OverlayContent;

    use super::{OverlayHandle, OverlaySink};

    #[derive(Default)]
    struct TestOverlay {
        events: Mutex<Vec<String>>,
    }

    impl OverlaySink for TestOverlay {
        fn show(&self, content: OverlayContent) {
            self.events
                .lock()
                .unwrap()
                .push(format!("show:{}:{}", content.title, content.detail));
        }

        fn hide_after(&self, milliseconds: i32) {
            self.events
                .lock()
                .unwrap()
                .push(format!("hide_after:{milliseconds}"));
        }
    }

    #[test]
    fn forwards_to_the_sink() {
        let overlay = Arc::new(TestOverlay::default());
        let handle = OverlayHandle::new(overlay.clone());
        handle.show("title", "detail", true);
        handle.hide_after(1500);
        assert_eq!(
            *overlay.events.lock().unwrap(),
            ["show:title:detail", "hide_after:1500"]
        );
    }

    #[test]
    fn disabled_overlay_ignores_updates() {
        let handle = OverlayHandle::disabled();
        handle.show("title", "detail", false);
        handle.hide_after(0);
    }
}
