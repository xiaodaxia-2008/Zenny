//! Recording session shared by the HTTP workers.
//!
//! Ported from the `RecordingService` slice of `recording_service.cpp` plus
//! the `startRecording`/`finishRecording` lambdas of `service_runtime.cpp`.
//! The Rust headless service captures the microphone, transcribes the result
//! and stores it in the history; hotkey handling, the overlay and text
//! insertion into the focused application belong to the platform phase.

use std::sync::Mutex;

use crate::audio::Recorder;

/// One finished capture: mono 16-bit samples and their rate.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct CapturedRecording {
    pub samples: Vec<i16>,
    pub sample_rate: u32,
}

/// What `GET /api/recording` reports.
#[derive(Debug, Clone, Default, PartialEq, Eq)]
pub struct RecordingSnapshot {
    pub recording: bool,
    pub text: String,
    pub error: String,
    /// Always empty until the hotkey layer is ported.
    pub hotkey_error: String,
    /// Always empty until the hotkey layer is ported.
    pub revision_hotkey_error: String,
}

/// Owns the active recorder and the last result, like the C++ service's
/// `recording`, `lastText` and `lastError`.
#[derive(Default)]
pub struct RecordingState {
    recorder: Mutex<Option<Recorder>>,
    last_text: Mutex<String>,
    last_error: Mutex<String>,
    hotkey_error: Mutex<String>,
    revision_hotkey_error: Mutex<String>,
}

impl RecordingState {
    pub fn snapshot(&self) -> RecordingSnapshot {
        RecordingSnapshot {
            recording: self
                .recorder
                .lock()
                .unwrap_or_else(|poisoned| poisoned.into_inner())
                .is_some(),
            text: self
                .last_text
                .lock()
                .unwrap_or_else(|poisoned| poisoned.into_inner())
                .clone(),
            error: self
                .last_error
                .lock()
                .unwrap_or_else(|poisoned| poisoned.into_inner())
                .clone(),
            hotkey_error: self
                .hotkey_error
                .lock()
                .unwrap_or_else(|poisoned| poisoned.into_inner())
                .clone(),
            revision_hotkey_error: self
                .revision_hotkey_error
                .lock()
                .unwrap_or_else(|poisoned| poisoned.into_inner())
                .clone(),
        }
    }

    /// Reports why the global shortcut could not be registered (or clears it).
    pub fn set_hotkey_error(&self, error: &str) {
        *self
            .hotkey_error
            .lock()
            .unwrap_or_else(|poisoned| poisoned.into_inner()) = error.to_owned();
    }

    pub fn set_revision_hotkey_error(&self, error: &str) {
        *self
            .revision_hotkey_error
            .lock()
            .unwrap_or_else(|poisoned| poisoned.into_inner()) = error.to_owned();
    }

    /// Starts capturing from the default input device.
    pub fn start(&self) -> Result<(), String> {
        let mut recorder = self
            .recorder
            .lock()
            .unwrap_or_else(|poisoned| poisoned.into_inner());
        if recorder.is_some() {
            return Err("already recording".to_owned());
        }
        *recorder = Some(Recorder::start(None)?);
        Ok(())
    }

    /// Stops capturing and returns the samples.
    pub fn stop(&self) -> Result<CapturedRecording, String> {
        let mut guard = self
            .recorder
            .lock()
            .unwrap_or_else(|poisoned| poisoned.into_inner());
        let recorder = guard.take().ok_or_else(|| "not recording".to_owned())?;
        let sample_rate = recorder.format().sample_rate;
        let samples = recorder.stop();
        Ok(CapturedRecording {
            samples,
            sample_rate,
        })
    }

    pub fn set_result(&self, text: &str, error: &str) {
        *self
            .last_text
            .lock()
            .unwrap_or_else(|poisoned| poisoned.into_inner()) = text.to_owned();
        *self
            .last_error
            .lock()
            .unwrap_or_else(|poisoned| poisoned.into_inner()) = error.to_owned();
    }
}

#[cfg(test)]
mod tests {
    use super::RecordingState;

    #[test]
    fn stop_without_start_reports_not_recording() {
        let state = RecordingState::default();
        assert_eq!(state.stop().unwrap_err(), "not recording");
        assert!(!state.snapshot().recording);
    }

    #[test]
    fn keeps_the_last_result() {
        let state = RecordingState::default();
        state.set_result("hello", "");
        let snapshot = state.snapshot();
        assert_eq!(snapshot.text, "hello");
        assert_eq!(snapshot.error, "");
    }

    #[test]
    fn reports_hotkey_errors() {
        let state = RecordingState::default();
        state.set_hotkey_error("cannot register shortcut");
        state.set_revision_hotkey_error("bad revision shortcut");
        let snapshot = state.snapshot();
        assert_eq!(snapshot.hotkey_error, "cannot register shortcut");
        assert_eq!(snapshot.revision_hotkey_error, "bad revision shortcut");
        state.set_hotkey_error("");
        assert_eq!(state.snapshot().hotkey_error, "");
    }
}
